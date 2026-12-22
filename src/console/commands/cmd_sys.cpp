#include "Commands.h"

#include <stdio.h>

#include "../ConsoleIo.h"
#include "../Logger.h"
#include "../../ble/PhoneLink.h"
#include "../../platform/ResetControl.h"
#include "../../service/ControlService.h"
#include "../../storage/KeyRepository.h"
#include "../../storage/NvsStore.h"
#include "../../util/Str.h"

namespace {

void cmdHelp(int argc, char** argv, CommandContext& ctx)
{
  ConsoleIo& out = *ctx.console;
  if (argc == 1) {
    out.print("OK help\r\n");
    for (size_t i = 0; i < ctx.table->count(); ++i) {
      const CommandDef& def = ctx.table->at(i);
      out.printf("  %-10s %s\r\n", def.name, def.summary != nullptr ? def.summary : "");
    }
    out.print("use 'help <cmd>' for usage\r\n");
    return;
  }
  if (argc != 2) {
    out.print("ERR invalid_arg usage=help [cmd]\r\n");
    return;
  }
  const CommandDef* def = ctx.table->find(argv[1]);
  if (def == nullptr) {
    out.printf("ERR unknown_command command=%s\r\n", argv[1]);
    return;
  }
  out.printf("OK help %s\r\n%s\r\n", def->name, def->usage != nullptr ? def->usage : "");
}

void cmdLog(int argc, char** argv, CommandContext& ctx)
{
  ConsoleIo& out = *ctx.console;
  if (argc == 1) {
    out.printf("OK log level=%s(%d)\r\n", Logger::levelName(ctx.logger->level()), ctx.logger->level());
    return;
  }
  if (argc != 2) {
    out.print("ERR invalid_arg usage=log [error|warn|info|debug|0..3]\r\n");
    return;
  }
  int level = 0;
  if (!Logger::parseLevel(argv[1], &level)) {
    out.print("ERR invalid_arg field=level values=error|warn|info|debug|0..3\r\n");
    return;
  }
  ctx.logger->setLevel(level);
  out.printf("OK log level=%s(%d)\r\n", Logger::levelName(level), level);
}

void cmdReboot(int argc, char** argv, CommandContext& ctx)
{
  (void)argv;
  if (argc != 1) {
    ctx.console->print("ERR invalid_arg usage=reboot\r\n");
    return;
  }
  Logger* logger = Logger::instance();
  if (logger != nullptr) {
    logger->info("audit", "console.reboot result=ok");
  }
  ctx.console->print("OK reboot\r\n");
  ctx.console->flush();
  ResetControl::rebootNow();
}

void cmdFactoryReset(int argc, char** argv, CommandContext& ctx)
{
  if (argc != 2 || !StrUtil::equalsIgnoreCase(argv[1], "--yes")) {
    ctx.console->print("ERR invalid_arg usage=factory-reset --yes\r\n");
    return;
  }
  if (ctx.phone == nullptr || !ctx.phone->started()) {
    ctx.console->print("ERR bond_clear_failed reason=ble_not_started\r\n");
    return;
  }
  const size_t bonds = ctx.phone->bondCount();
  if (bonds > 0) {
    const char* why = nullptr;
    if (!ctx.phone->deleteAllBonds(&why)) {
      ctx.console->printf("ERR bond_clear_failed reason=%s\r\n", why != nullptr ? why : "unknown");
      return;
    }
  }
  if (!ctx.keys->wipeAll()) {
    ctx.console->print("ERR nvs_clear_failed\r\n");
    return;
  }
  Logger* logger = Logger::instance();
  if (logger != nullptr) {
    logger->info("audit", "console.factory_reset bonds_removed=%u result=ok", static_cast<unsigned>(bonds));
  }
  ctx.console->printf("OK factory-reset cleared=keys,auto,bonds bonds_removed=%u\r\n",
                      static_cast<unsigned>(bonds));
  ctx.console->flush();
  ResetControl::rebootNow();
}

}  // namespace

void registerSysCommands(CommandTable& table)
{
  table.add({"help", "  help [cmd]", "列出命令或查看某命令用法", cmdHelp});
  table.add({"log", "  log [error|warn|info|debug|0..3]", "查看或设置日志级别", cmdLog});
  table.add({"reboot", "  reboot", "重启设备", cmdReboot});
  table.add({"factory-reset", "  factory-reset --yes", "清空 NVS 密钥、自动化配置与全部蓝牙绑定并重启", cmdFactoryReset});
}
