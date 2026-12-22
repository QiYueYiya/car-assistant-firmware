#include "Commands.h"

#include <Arduino.h>

#include <stdio.h>

#include "../ConsoleIo.h"
#include "../../ble/PhoneLink.h"
#include "../../util/Str.h"

namespace {

void printPairUsage(CommandContext& ctx)
{
  ctx.console->print(
      "ERR invalid_arg usage:\r\n"
      "  pair [status]\r\n"
      "  pair start [window_s 10..900]\r\n"
      "  pair stop\r\n"
      "  bond list\r\n"
      "  bond remove <mac|all>\r\n");
}

void cmdPair(int argc, char** argv, CommandContext& ctx)
{
  ConsoleIo& out = *ctx.console;
  if (ctx.phone == nullptr) {
    out.print("ERR phone_unavailable\r\n");
    return;
  }
  PhoneLink& phone = *ctx.phone;
  const int64_t now = static_cast<int64_t>(millis());

  if (argc == 1 || (argc == 2 && StrUtil::equalsIgnoreCase(argv[1], "status"))) {
    if (argc > 2) {
      printPairUsage(ctx);
      return;
    }
    out.printf(
        "OK pair device=%s mode=%s adv=%s phone=%s bonds=%u online=%u hid=%u rssi=%d window_s=%d "
        "used=%u max=%u dropped=%lu\r\n",
        phone.deviceName(), phone.pairModeName(), phone.advModeName(), phone.phoneStateName(),
        static_cast<unsigned>(phone.bondCount()), static_cast<unsigned>(phone.onlineCount()),
        static_cast<unsigned>(phone.hidReadyCount()), phone.primaryRssi(),
        static_cast<int>(phone.pairingRemainingSeconds(now)), phone.pairingWindowActive() ? 1u : 0u,
        static_cast<unsigned>(CONSOLE_PHONE_MAX_BONDS), static_cast<unsigned long>(phone.droppedEvents()));
    return;
  }

  if (StrUtil::equalsIgnoreCase(argv[1], "start")) {
    if (argc > 3) {
      printPairUsage(ctx);
      return;
    }
    uint32_t seconds = CONSOLE_PHONE_PAIR_WINDOW_DEFAULT_S;
    if (argc == 3) {
      if (!StrUtil::parseU32Decimal(argv[2], &seconds) ||
          seconds < CONSOLE_PHONE_PAIR_WINDOW_MIN_S || seconds > CONSOLE_PHONE_PAIR_WINDOW_MAX_S) {
        out.printf("ERR invalid_arg field=window_s range=%u..%u\r\n",
                   static_cast<unsigned>(CONSOLE_PHONE_PAIR_WINDOW_MIN_S),
                   static_cast<unsigned>(CONSOLE_PHONE_PAIR_WINDOW_MAX_S));
        return;
      }
    }
    const char* why = nullptr;
    if (!phone.openPairingWindow(seconds, &why)) {
      out.printf("ERR pair_start_rejected reason=%s\r\n", why != nullptr ? why : "unknown");
      return;
    }
    out.printf("OK pair start window_s=%lu mode=%s\r\n", static_cast<unsigned long>(seconds),
               phone.pairModeName());
    return;
  }

  if (StrUtil::equalsIgnoreCase(argv[1], "stop")) {
    if (argc != 2) {
      printPairUsage(ctx);
      return;
    }
    phone.closePairingWindow();
    out.printf("OK pair stop mode=%s bonds=%u\r\n", phone.pairModeName(),
               static_cast<unsigned>(phone.bondCount()));
    return;
  }

  printPairUsage(ctx);
}

void cmdBond(int argc, char** argv, CommandContext& ctx)
{
  ConsoleIo& out = *ctx.console;
  if (ctx.phone == nullptr) {
    out.print("ERR phone_unavailable\r\n");
    return;
  }
  PhoneLink& phone = *ctx.phone;
  if (argc < 2) {
    printPairUsage(ctx);
    return;
  }

  if (StrUtil::equalsIgnoreCase(argv[1], "list") || StrUtil::equalsIgnoreCase(argv[1], "show")) {
    if (argc != 2) {
      printPairUsage(ctx);
      return;
    }
    PhoneBond bonds[CONSOLE_PHONE_MAX_BONDS] = {};
    const size_t count = phone.copyBonds(bonds, CONSOLE_PHONE_MAX_BONDS);
    out.printf("OK bond count=%u", static_cast<unsigned>(count));
    for (size_t i = 0; i < count; ++i) {
      out.printf("%s%s", i == 0 ? " addrs=" : ",", bonds[i].addr);
    }
    out.print("\r\n");
    return;
  }

  if (StrUtil::equalsIgnoreCase(argv[1], "remove")) {
    if (argc != 3) {
      printPairUsage(ctx);
      return;
    }
    const char* why = nullptr;
    if (StrUtil::equalsIgnoreCase(argv[2], "all")) {
      const size_t before = phone.bondCount();
      if (!phone.deleteAllBonds(&why)) {
        out.printf("ERR bond_remove_rejected reason=%s\r\n", why != nullptr ? why : "unknown");
        return;
      }
      out.printf("OK bond remove all=1 removed=%u count=%u mode=%s\r\n", static_cast<unsigned>(before),
                 static_cast<unsigned>(phone.bondCount()), phone.pairModeName());
      return;
    }
    const size_t before = phone.bondCount();
    if (!phone.deleteBond(argv[2], &why)) {
      out.printf("ERR bond_remove_rejected reason=%s\r\n", why != nullptr ? why : "unknown");
      return;
    }
    out.printf("OK bond remove addr=%s removed=%u count=%u mode=%s\r\n", argv[2],
               static_cast<unsigned>(before - phone.bondCount()), static_cast<unsigned>(phone.bondCount()),
               phone.pairModeName());
    return;
  }

  printPairUsage(ctx);
}

}  // namespace

void registerPairCommands(CommandTable& table)
{
  table.add({"pair",
             "  pair [status] | pair start [window_s] | pair stop",
             "查看配对状态、开启或关闭配对广播窗口", cmdPair});
  table.add({"bond", "  bond list | bond remove <mac|all>", "查看或删除已绑定手机", cmdBond});
}
