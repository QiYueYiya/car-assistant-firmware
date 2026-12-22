#include "Commands.h"

#include <string.h>

#include "../ConsoleIo.h"
#include "../Logger.h"
#include "../../storage/KeyRepository.h"
#include "../../util/Hex.h"
#include "../../util/LegacyPwd.h"
#include "../../util/Names.h"
#include "../../util/Str.h"

namespace {

bool parseAddrType(const char* text, uint8_t* out)
{
  if (strcmp(text, "0") == 0) {
    *out = 0;
    return true;
  }
  if (strcmp(text, "1") == 0) {
    *out = 1;
    return true;
  }
  return false;
}

void printKeyUsage(CommandContext& ctx)
{
  ctx.console->print(
      "ERR invalid_arg usage:\r\n"
      "  key legacy set <mac> <addr_type> <uid11> <pwd28>\r\n"
      "  key dk set <mac> <addr_type> <slot> <hexdk>\r\n"
      "  key show\r\n"
      "  key clear\r\n");
}

void keyLegacySet(int argc, char** argv, CommandContext& ctx)
{
  ConsoleIo& out = *ctx.console;
  if (argc != 7) {
    out.print("ERR invalid_arg usage=key legacy set <mac> <addr_type> <uid11> <pwd28>\r\n");
    return;
  }
  uint8_t mac[BYD_MAC_LEN] = {};
  if (!HexUtil::parseMac(argv[3], mac)) {
    out.print("ERR invalid_arg field=mac format=AA:BB:CC:DD:EE:FF\r\n");
    return;
  }
  uint8_t addrType = 0;
  if (!parseAddrType(argv[4], &addrType)) {
    out.print("ERR invalid_arg field=addr_type values=0|1\r\n");
    return;
  }
  if (strlen(argv[5]) != BYD_LEGACY_UID_LEN) {
    out.print("ERR invalid_arg field=uid reason=length_must_be_11\r\n");
    return;
  }
  const char* pwd = argv[6];
  if (strlen(pwd) != LegacyPwd::kHexLen) {
    out.print("ERR invalid_arg field=pwd28 reason=pwd_length_must_be_28\r\n");
    return;
  }
  const char* why = nullptr;
  if (!LegacyPwd::validateHex28(pwd, &why)) {
    out.printf("ERR invalid_arg field=pwd28 reason=%s\r\n", why != nullptr ? why : "pwd_not_hex");
    return;
  }

  BydLegacyKey key = {};
  memcpy(key.mac, mac, BYD_MAC_LEN);
  key.addr_type = addrType;
  memcpy(key.uid, argv[5], BYD_LEGACY_UID_LEN);
  if (!bydLegacyKeySetPwd(key, pwd)) {
    out.print("ERR invalid_arg field=pwd28 reason=pwd_not_hex\r\n");
    return;
  }

  if (!ctx.keys->saveLegacy(key, &why)) {
    out.printf("ERR key_rejected key=legacy reason=%s\r\n", why != nullptr ? why : "unknown");
    return;
  }
  Logger* logger = Logger::instance();
  if (logger != nullptr) {
    logger->info("audit", "console.key.legacy result=ok");
  }
  out.print("OK key legacy set configured=1\r\n");
}

void keyDkSet(int argc, char** argv, CommandContext& ctx)
{
  ConsoleIo& out = *ctx.console;
  if (argc != 7) {
    out.print("ERR invalid_arg usage=key dk set <mac> <addr_type> <slot> <hexdk>\r\n");
    return;
  }
  uint8_t mac[BYD_MAC_LEN] = {};
  if (!HexUtil::parseMac(argv[3], mac)) {
    out.print("ERR invalid_arg field=mac format=AA:BB:CC:DD:EE:FF\r\n");
    return;
  }
  uint8_t addrType = 0;
  if (!parseAddrType(argv[4], &addrType)) {
    out.print("ERR invalid_arg field=addr_type values=0|1\r\n");
    return;
  }
  uint32_t slot = 0;
  if (!StrUtil::parseU32Decimal(argv[5], &slot) || slot > 255u) {
    out.print("ERR invalid_arg field=slot range=0..255\r\n");
    return;
  }
  uint8_t dkBytes[BYD_DK_MAX_LEN] = {};
  size_t dkLen = 0;
  if (!HexUtil::parseHexBytes(argv[6], dkBytes, sizeof(dkBytes), &dkLen) || dkLen == 0) {
    out.print("ERR invalid_arg field=dk_hex format=even_hex_1_to_32_bytes\r\n");
    return;
  }

  BydDkKey key = {};
  memcpy(key.mac, mac, BYD_MAC_LEN);
  key.addr_type = addrType;
  key.key_slot = static_cast<uint8_t>(slot);
  key.dk_len = static_cast<uint8_t>(dkLen);
  memcpy(key.dk, dkBytes, dkLen);

  const char* why = nullptr;
  if (!ctx.keys->saveDk(key, &why)) {
    out.printf("ERR key_rejected key=dk reason=%s\r\n", why != nullptr ? why : "unknown");
    return;
  }
  Logger* logger = Logger::instance();
  if (logger != nullptr) {
    logger->info("audit", "console.key.dk result=ok");
  }
  out.print("OK key dk set configured=1\r\n");
}

void keyShow(int argc, char** argv, CommandContext& ctx)
{
  (void)argv;
  ConsoleIo& out = *ctx.console;
  if (argc != 2) {
    printKeyUsage(ctx);
    return;
  }

  out.printf("OK key show family=%s legacy=%s", keyFamilyName(ctx.keys->family()),
             ctx.keys->hasLegacy() ? "present" : "absent");
  if (ctx.keys->hasLegacy()) {
    BydLegacyKey legacy = {};
    if (ctx.keys->loadLegacy(&legacy)) {
      char masked[24];
      char pwdMask[LegacyPwd::kHexLen + 1];
      HexUtil::formatMacMasked(legacy.mac, masked, sizeof(masked));
      memset(pwdMask, '*', LegacyPwd::kHexLen);
      pwdMask[LegacyPwd::kHexLen] = '\0';
      out.printf(" legacy_mac=%s legacy_addr_type=%u legacy_uid=*********** legacy_pwd=%s", masked,
                 static_cast<unsigned>(legacy.addr_type), pwdMask);
    }
  }
  out.printf(" dk=%s", ctx.keys->hasDk() ? "present" : "absent");
  if (ctx.keys->hasDk()) {
    BydDkKey dk = {};
    if (ctx.keys->loadDk(&dk)) {
      char masked[24];
      HexUtil::formatMacMasked(dk.mac, masked, sizeof(masked));
      out.printf(" dk_mac=%s dk_addr_type=%u dk_slot=%u dk_len=%u dk_value=***", masked,
                 static_cast<unsigned>(dk.addr_type), static_cast<unsigned>(dk.key_slot),
                 static_cast<unsigned>(dk.dk_len));
    }
  }
  out.print("\r\n");
}

void keyClear(int argc, char** argv, CommandContext& ctx)
{
  (void)argv;
  if (argc != 2) {
    printKeyUsage(ctx);
    return;
  }
  ctx.keys->clearKeys();
  Logger* logger = Logger::instance();
  if (logger != nullptr) {
    logger->info("audit", "console.key.clear result=ok");
  }
  ctx.console->print("OK key clear legacy=removed dk=removed\r\n");
}

void cmdKey(int argc, char** argv, CommandContext& ctx)
{
  if (argc < 2) {
    printKeyUsage(ctx);
    return;
  }
  if (StrUtil::equalsIgnoreCase(argv[1], "show")) {
    keyShow(argc, argv, ctx);
    return;
  }
  if (StrUtil::equalsIgnoreCase(argv[1], "clear")) {
    keyClear(argc, argv, ctx);
    return;
  }
  if (argc >= 3 && StrUtil::equalsIgnoreCase(argv[1], "legacy") && StrUtil::equalsIgnoreCase(argv[2], "set")) {
    keyLegacySet(argc, argv, ctx);
    return;
  }
  if (argc >= 3 && StrUtil::equalsIgnoreCase(argv[1], "dk") && StrUtil::equalsIgnoreCase(argv[2], "set")) {
    keyDkSet(argc, argv, ctx);
    return;
  }
  printKeyUsage(ctx);
}

void cmdFamily(int argc, char** argv, CommandContext& ctx)
{
  ConsoleIo& out = *ctx.console;
  if (argc == 1) {
    out.printf("OK family value=%s\r\n", keyFamilyName(ctx.keys->family()));
    return;
  }
  if (argc != 2) {
    out.print("ERR invalid_arg usage=family [auto|legacy|dk]\r\n");
    return;
  }
  BydKeyFamily family = BYD_KEY_NONE;
  if (StrUtil::equalsIgnoreCase(argv[1], "auto")) {
    family = BYD_KEY_NONE;
  } else if (StrUtil::equalsIgnoreCase(argv[1], "legacy")) {
    family = BYD_KEY_LEGACY;
  } else if (StrUtil::equalsIgnoreCase(argv[1], "dk")) {
    family = BYD_KEY_DK;
  } else {
    out.printf("ERR invalid_arg field=family values=auto|legacy|dk\r\n");
    return;
  }
  if (!ctx.keys->setFamily(family)) {
    out.print("ERR nvs_write_failed target=family\r\n");
    return;
  }
  Logger* logger = Logger::instance();
  if (logger != nullptr) {
    logger->info("audit", "console.key.family result=ok");
  }
  out.printf("OK family value=%s\r\n", keyFamilyName(family));
}

}  // namespace

void registerKeyCommands(CommandTable& table)
{
  table.add({"key",
             "  key legacy set <mac> <addr_type> <uid11> <pwd28>\r\n"
             "  key dk set <mac> <addr_type> <slot> <hexdk>\r\n"
             "  key show | key clear",
             "配置、查看、清除 Legacy / DK 密钥", cmdKey});
  table.add({"family", "  family [auto|legacy|dk]", "查看或设置钥匙家族选择", cmdFamily});
}
