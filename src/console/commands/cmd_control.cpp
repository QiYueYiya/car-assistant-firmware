#include "Commands.h"

#include <string.h>

#include "../ConsoleIo.h"
#include "../../service/ControlService.h"
#include "../../util/Hex.h"
#include "../../util/Names.h"
#include "../../util/Str.h"

namespace {

bool ensureStarted(CommandContext& ctx)
{
  if (ctx.control->started()) {
    return true;
  }
  ctx.console->print("ERR not_started\r\n");
  return false;
}

void respondAccept(CommandContext& ctx, const char* command, BydAccept accept)
{
  if (accept == BYD_ACCEPT_ACCEPTED) {
    ctx.console->printf("OK %s accept=accepted\r\n", command);
  } else {
    ctx.console->printf("ERR %s cmd=%s\r\n", acceptName(accept), command);
  }
}

void cmdUnlock(int argc, char** argv, CommandContext& ctx)
{
  ConsoleIo& out = *ctx.console;
  if (!ensureStarted(ctx)) {
    return;
  }
  BydUnlockOptions opt = {};
  for (int i = 1; i < argc; ++i) {
    if (StrUtil::equalsIgnoreCase(argv[i], "--ac")) {
      opt.ac_after = true;
    } else {
      out.printf("ERR invalid_arg option=%s usage=unlock [--ac]\r\n", argv[i]);
      return;
    }
  }
  respondAccept(ctx, "unlock", ctx.control->unlock(opt));
}

void cmdLock(int argc, char** argv, CommandContext& ctx)
{
  ConsoleIo& out = *ctx.console;
  if (!ensureStarted(ctx)) {
    return;
  }
  BydLockOptions opt = {};
  opt.lock_step_ms = static_cast<uint16_t>(PROXIMITY_LOCK_STEP_DEFAULT_MS);
  bool powerCmdGiven = false;
  bool windowCmdGiven = false;

  for (int i = 1; i < argc; ++i) {
    if (StrUtil::equalsIgnoreCase(argv[i], "--power-off")) {
      opt.power_off = true;
    } else if (StrUtil::equalsIgnoreCase(argv[i], "--close-windows")) {
      opt.close_windows = true;
    } else if (StrUtil::equalsIgnoreCase(argv[i], "--power-cmd")) {
      if (i + 1 >= argc) {
        out.print("ERR invalid_arg option=--power-cmd reason=missing_value\r\n");
        return;
      }
      const char* value = argv[++i];
      size_t parsed = 0;
      if (!HexUtil::parseHexBytes(value, &opt.power_cmd, 1, &parsed) || parsed != 1) {
        out.print("ERR invalid_arg field=power_cmd values=08|09\r\n");
        return;
      }
      powerCmdGiven = true;
    } else if (StrUtil::equalsIgnoreCase(argv[i], "--window-cmd")) {
      if (i + 1 >= argc) {
        out.print("ERR invalid_arg option=--window-cmd reason=missing_value\r\n");
        return;
      }
      const char* value = argv[++i];
      size_t parsed = 0;
      if (!HexUtil::parseHexBytes(value, &opt.window_cmd, 1, &parsed) || parsed != 1) {
        out.print("ERR invalid_arg field=window_cmd values=0c|0b\r\n");
        return;
      }
      windowCmdGiven = true;
    } else {
      out.printf("ERR invalid_arg option=%s\r\n", argv[i]);
      return;
    }
  }

  if (opt.power_cmd != 0 && opt.power_cmd != BYD_CMD_POWER_OFF && opt.power_cmd != BYD_CMD_POWER_OFF_ALT) {
    out.print("ERR invalid_arg field=power_cmd values=08|09\r\n");
    return;
  }
  if (opt.window_cmd != 0 && opt.window_cmd != BYD_CMD_CLOSE_WINDOWS && opt.window_cmd != BYD_CMD_CLOSE_WINDOWS_ALT) {
    out.print("ERR invalid_arg field=window_cmd values=0c|0b\r\n");
    return;
  }
  if (powerCmdGiven && !opt.power_off) {
    out.print("ERR invalid_arg option=--power-cmd reason=requires_--power-off\r\n");
    return;
  }
  if (windowCmdGiven && !opt.close_windows) {
    out.print("ERR invalid_arg option=--window-cmd reason=requires_--close-windows\r\n");
    return;
  }

  respondAccept(ctx, "lock", ctx.control->lock(opt));
}

void cmdAc(int argc, char** argv, CommandContext& ctx)
{
  (void)argv;
  if (!ensureStarted(ctx)) {
    return;
  }
  if (argc != 1) {
    ctx.console->print("ERR invalid_arg usage=ac\r\n");
    return;
  }
  respondAccept(ctx, "ac", ctx.control->acOn());
}

void cmdPoweroff(int argc, char** argv, CommandContext& ctx)
{
  (void)argv;
  if (!ensureStarted(ctx)) {
    return;
  }
  if (argc != 1) {
    ctx.console->print("ERR invalid_arg usage=poweroff\r\n");
    return;
  }
  respondAccept(ctx, "poweroff", ctx.control->powerOff());
}

void cmdWindows(int argc, char** argv, CommandContext& ctx)
{
  (void)argv;
  if (!ensureStarted(ctx)) {
    return;
  }
  if (argc != 1) {
    ctx.console->print("ERR invalid_arg usage=windows\r\n");
    return;
  }
  respondAccept(ctx, "windows", ctx.control->closeWindows());
}

void cmdTrunk(int argc, char** argv, CommandContext& ctx)
{
  ConsoleIo& out = *ctx.console;
  (void)argv;
  if (!ensureStarted(ctx)) {
    return;
  }
  if (argc != 1) {
    out.print("ERR invalid_arg usage=trunk\r\n");
    return;
  }
  respondAccept(ctx, "trunk", ctx.control->openTrunk());
}

void cmdLockstate(int argc, char** argv, CommandContext& ctx)
{
  ConsoleIo& out = *ctx.console;
  if (!ensureStarted(ctx)) {
    return;
  }
  if (argc > 2) {
    out.print("ERR invalid_arg usage=lockstate [timeout_ms]\r\n");
    return;
  }
  uint32_t timeout = 0;
  if (argc == 2) {
    if (!StrUtil::parseU32Decimal(argv[1], &timeout)) {
      out.print("ERR invalid_arg field=timeout_ms format=decimal\r\n");
      return;
    }
    if (timeout != 0 && (timeout < 1000u || timeout > 15000u)) {
      out.print("ERR invalid_arg field=timeout_ms range=0_or_1000..15000\r\n");
      return;
    }
  }
  respondAccept(ctx, "lockstate", ctx.control->requestLockState(timeout));
}

void cmdCancel(int argc, char** argv, CommandContext& ctx)
{
  (void)argv;
  if (!ensureStarted(ctx)) {
    return;
  }
  if (argc != 1) {
    ctx.console->print("ERR invalid_arg usage=cancel\r\n");
    return;
  }
  ctx.control->cancel();
  ctx.console->print("OK cancel accept=accepted\r\n");
}

}  // namespace

void registerControlCommands(CommandTable& table)
{
  table.add({"unlock", "  unlock [--ac]", "解锁；--ac 解锁成功后联动开空调", cmdUnlock});
  table.add({"lock",
             "  lock [--power-off] [--close-windows] [--power-cmd 08|09] [--window-cmd 0c|0b]",
             "锁车；可下电、关窗并覆盖指令码", cmdLock});
  table.add({"ac", "  ac", "开启空调", cmdAc});
  table.add({"poweroff", "  poweroff", "下电", cmdPoweroff});
  table.add({"windows", "  windows", "关闭车窗", cmdWindows});
  table.add({"trunk", "  trunk", "打开后备箱（指令 0x06）", cmdTrunk});
  table.add({"lockstate", "  lockstate [timeout_ms]", "只读锁态（超时 0 或 1000..15000）", cmdLockstate});
  table.add({"cancel", "  cancel", "取消排队请求并中止当前任务", cmdCancel});
}
