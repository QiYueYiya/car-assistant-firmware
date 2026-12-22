#include "Commands.h"

#include <Arduino.h>

#include <stddef.h>
#include <stdint.h>

#include "../ConsoleIo.h"
#include "../../service/ProximityService.h"
#include "../../storage/AutoConfigRepository.h"
#include "../../util/Hex.h"
#include "../../util/Str.h"

namespace {

void printAutoUsage(CommandContext& ctx)
{
  ctx.console->print(
      "ERR invalid_arg usage:\r\n"
      "  auto [show]\r\n"
      "  auto enable on|off\r\n"
      "  auto unlock on|off [--ac]\r\n"
      "  auto lock on|off [--power-off] [--close-windows] [--power-cmd 08|09] [--window-cmd 0c|0b]\r\n"
      "  auto range <near -100..-20> <far -110..near-1>\r\n"
      "  auto cooldown <5..3600>\r\n"
      "  auto timeout <8..300>\r\n"
      "  auto samples <1..3>\r\n"
      "  auto far-samples <1..3>\r\n"
      "  auto steps <0..3000> (step 100)\r\n"
      "  auto reset\r\n");
}

bool parseOnOff(const char* text, bool* out)
{
  if (StrUtil::equalsIgnoreCase(text, "on")) {
    *out = true;
    return true;
  }
  if (StrUtil::equalsIgnoreCase(text, "off")) {
    *out = false;
    return true;
  }
  return false;
}

void printAutoOk(CommandContext& ctx)
{
  const AutoConfig& cfg = ctx.proximity->config();
  const int64_t now = static_cast<int64_t>(millis());
  ctx.console->printf(
      "OK auto auto_enabled=%u auto_unlock=%u auto_lock=%u unlock_ac=%u lock_power_off=%u "
      "lock_close_windows=%u power_cmd=%02x window_cmd=%02x near=%d far=%d cooldown_s=%u "
      "timeout_s=%u near_samples=%u far_samples=%u lock_step_ms=%u zone=%s state=%s detail=%s "
      "cooldown_s_left=%d\r\n",
      static_cast<unsigned>(cfg.auto_enabled), static_cast<unsigned>(cfg.auto_unlock),
      static_cast<unsigned>(cfg.auto_lock), static_cast<unsigned>(cfg.unlock_ac),
      static_cast<unsigned>(cfg.lock_power_off), static_cast<unsigned>(cfg.lock_close_windows),
      static_cast<unsigned>(cfg.power_cmd), static_cast<unsigned>(cfg.window_cmd),
      static_cast<int>(cfg.near), static_cast<int>(cfg.far), static_cast<unsigned>(cfg.cooldown_s),
      static_cast<unsigned>(cfg.timeout_s), static_cast<unsigned>(cfg.near_samples),
      static_cast<unsigned>(cfg.far_samples), static_cast<unsigned>(cfg.lock_step_ms),
      ctx.proximity->zoneName(), ctx.proximity->stateName(), ctx.proximity->detail(now),
      ctx.proximity->cooldownSeconds(now));
}

bool applyAutoConfig(CommandContext& ctx, const AutoConfig& cfg)
{
  const char* why = nullptr;
  if (!ctx.proximity->applyConfig(cfg, &why)) {
    ctx.console->printf("ERR auto_rejected reason=%s\r\n", why != nullptr ? why : "unknown");
    return false;
  }
  return true;
}

void autoUnlock(CommandContext& ctx, int argc, char** argv)
{
  ConsoleIo& out = *ctx.console;
  if (argc != 3 && argc != 4) {
    printAutoUsage(ctx);
    return;
  }
  bool on = false;
  if (!parseOnOff(argv[2], &on)) {
    out.print("ERR invalid_arg field=state values=on|off\r\n");
    return;
  }
  bool ac = false;
  if (argc == 4) {
    if (!on || !StrUtil::equalsIgnoreCase(argv[3], "--ac")) {
      out.print("ERR invalid_arg option=--ac reason=requires_on\r\n");
      return;
    }
    ac = true;
  }
  AutoConfig cfg = ctx.proximity->config();
  cfg.auto_unlock = on ? 1 : 0;
  cfg.unlock_ac = (on && ac) ? 1 : 0;
  if (!applyAutoConfig(ctx, cfg)) {
    return;
  }
  printAutoOk(ctx);
}

void autoLock(CommandContext& ctx, int argc, char** argv)
{
  ConsoleIo& out = *ctx.console;
  if (argc < 3) {
    printAutoUsage(ctx);
    return;
  }
  bool on = false;
  if (!parseOnOff(argv[2], &on)) {
    out.print("ERR invalid_arg field=state values=on|off\r\n");
    return;
  }
  if (!on && argc != 3) {
    out.print("ERR invalid_arg reason=options_require_on\r\n");
    return;
  }

  AutoConfig cfg = ctx.proximity->config();
  cfg.auto_lock = on ? 1 : 0;
  if (on) {
    cfg.lock_power_off = 0;
    cfg.lock_close_windows = 0;
    cfg.power_cmd = 0x08;
    cfg.window_cmd = 0x0C;
    bool powerCmdGiven = false;
    bool windowCmdGiven = false;
    for (int i = 3; i < argc; ++i) {
      if (StrUtil::equalsIgnoreCase(argv[i], "--power-off")) {
        cfg.lock_power_off = 1;
      } else if (StrUtil::equalsIgnoreCase(argv[i], "--close-windows")) {
        cfg.lock_close_windows = 1;
      } else if (StrUtil::equalsIgnoreCase(argv[i], "--power-cmd")) {
        if (i + 1 >= argc) {
          out.print("ERR invalid_arg option=--power-cmd reason=missing_value\r\n");
          return;
        }
        uint8_t value = 0;
        size_t parsed = 0;
        const char* text = argv[++i];
        if (!HexUtil::parseHexBytes(text, &value, 1, &parsed) || parsed != 1 ||
            (value != 0x08 && value != 0x09)) {
          out.print("ERR invalid_arg field=power_cmd values=08|09\r\n");
          return;
        }
        cfg.power_cmd = value;
        powerCmdGiven = true;
      } else if (StrUtil::equalsIgnoreCase(argv[i], "--window-cmd")) {
        if (i + 1 >= argc) {
          out.print("ERR invalid_arg option=--window-cmd reason=missing_value\r\n");
          return;
        }
        uint8_t value = 0;
        size_t parsed = 0;
        const char* text = argv[++i];
        if (!HexUtil::parseHexBytes(text, &value, 1, &parsed) || parsed != 1 ||
            (value != 0x0C && value != 0x0B)) {
          out.print("ERR invalid_arg field=window_cmd values=0c|0b\r\n");
          return;
        }
        cfg.window_cmd = value;
        windowCmdGiven = true;
      } else {
        out.printf("ERR invalid_arg option=%s\r\n", argv[i]);
        return;
      }
    }
    if (powerCmdGiven && !cfg.lock_power_off) {
      out.print("ERR invalid_arg option=--power-cmd reason=requires_--power-off\r\n");
      return;
    }
    if (windowCmdGiven && !cfg.lock_close_windows) {
      out.print("ERR invalid_arg option=--window-cmd reason=requires_--close-windows\r\n");
      return;
    }
  }

  if (!applyAutoConfig(ctx, cfg)) {
    return;
  }
  printAutoOk(ctx);
}

void autoRange(CommandContext& ctx, int argc, char** argv)
{
  ConsoleIo& out = *ctx.console;
  if (argc != 4) {
    printAutoUsage(ctx);
    return;
  }
  int32_t near = 0;
  int32_t far = 0;
  if (!StrUtil::parseI32Decimal(argv[2], &near) || !StrUtil::parseI32Decimal(argv[3], &far)) {
    out.print("ERR invalid_arg field=range format=decimal\r\n");
    return;
  }
  if (near < PROXIMITY_NEAR_MIN || near > PROXIMITY_NEAR_MAX || far < PROXIMITY_FAR_MIN || far >= near) {
    out.printf("ERR invalid_arg field=range near_range=%d..%d far_range=%d..near-1\r\n",
               PROXIMITY_NEAR_MIN, PROXIMITY_NEAR_MAX, PROXIMITY_FAR_MIN);
    return;
  }
  AutoConfig cfg = ctx.proximity->config();
  cfg.near = static_cast<int8_t>(near);
  cfg.far = static_cast<int8_t>(far);
  if (!applyAutoConfig(ctx, cfg)) {
    return;
  }
  printAutoOk(ctx);
}

void autoCooldown(CommandContext& ctx, int argc, char** argv)
{
  ConsoleIo& out = *ctx.console;
  if (argc != 3) {
    printAutoUsage(ctx);
    return;
  }
  uint32_t value = 0;
  if (!StrUtil::parseU32Decimal(argv[2], &value) || value < PROXIMITY_COOLDOWN_MIN_S ||
      value > PROXIMITY_COOLDOWN_MAX_S) {
    out.printf("ERR invalid_arg field=cooldown_s range=%u..%u\r\n",
               static_cast<unsigned>(PROXIMITY_COOLDOWN_MIN_S),
               static_cast<unsigned>(PROXIMITY_COOLDOWN_MAX_S));
    return;
  }
  AutoConfig cfg = ctx.proximity->config();
  cfg.cooldown_s = static_cast<uint16_t>(value);
  if (!applyAutoConfig(ctx, cfg)) {
    return;
  }
  printAutoOk(ctx);
}

void autoTimeout(CommandContext& ctx, int argc, char** argv)
{
  ConsoleIo& out = *ctx.console;
  if (argc != 3) {
    printAutoUsage(ctx);
    return;
  }
  uint32_t value = 0;
  if (!StrUtil::parseU32Decimal(argv[2], &value) || value < PROXIMITY_TIMEOUT_MIN_S ||
      value > PROXIMITY_TIMEOUT_MAX_S) {
    out.printf("ERR invalid_arg field=timeout_s range=%u..%u\r\n",
               static_cast<unsigned>(PROXIMITY_TIMEOUT_MIN_S),
               static_cast<unsigned>(PROXIMITY_TIMEOUT_MAX_S));
    return;
  }
  AutoConfig cfg = ctx.proximity->config();
  cfg.timeout_s = static_cast<uint16_t>(value);
  if (!applyAutoConfig(ctx, cfg)) {
    return;
  }
  printAutoOk(ctx);
}

void autoSamples(CommandContext& ctx, int argc, char** argv)
{
  ConsoleIo& out = *ctx.console;
  if (argc != 3) {
    printAutoUsage(ctx);
    return;
  }
  uint32_t value = 0;
  if (!StrUtil::parseU32Decimal(argv[2], &value) || value < PROXIMITY_NEAR_SAMPLES_MIN ||
      value > PROXIMITY_NEAR_SAMPLES_MAX) {
    out.printf("ERR invalid_arg field=near_samples range=%u..%u\r\n",
               static_cast<unsigned>(PROXIMITY_NEAR_SAMPLES_MIN),
               static_cast<unsigned>(PROXIMITY_NEAR_SAMPLES_MAX));
    return;
  }
  AutoConfig cfg = ctx.proximity->config();
  cfg.near_samples = static_cast<uint8_t>(value);
  if (!applyAutoConfig(ctx, cfg)) {
    return;
  }
  printAutoOk(ctx);
}

void autoFarSamples(CommandContext& ctx, int argc, char** argv)
{
  ConsoleIo& out = *ctx.console;
  if (argc != 3) {
    printAutoUsage(ctx);
    return;
  }
  uint32_t value = 0;
  if (!StrUtil::parseU32Decimal(argv[2], &value) || value < PROXIMITY_FAR_SAMPLES_MIN ||
      value > PROXIMITY_FAR_SAMPLES_MAX) {
    out.printf("ERR invalid_arg field=far_samples range=%u..%u\r\n",
               static_cast<unsigned>(PROXIMITY_FAR_SAMPLES_MIN),
               static_cast<unsigned>(PROXIMITY_FAR_SAMPLES_MAX));
    return;
  }
  AutoConfig cfg = ctx.proximity->config();
  cfg.far_samples = static_cast<uint8_t>(value);
  if (!applyAutoConfig(ctx, cfg)) {
    return;
  }
  printAutoOk(ctx);
}

void autoEnable(CommandContext& ctx, int argc, char** argv)
{
  ConsoleIo& out = *ctx.console;
  if (argc != 3) {
    printAutoUsage(ctx);
    return;
  }
  bool on = false;
  if (!parseOnOff(argv[2], &on)) {
    out.print("ERR invalid_arg field=state values=on|off\r\n");
    return;
  }
  AutoConfig cfg = ctx.proximity->config();
  cfg.auto_enabled = on ? 1 : 0;
  if (!applyAutoConfig(ctx, cfg)) {
    return;
  }
  printAutoOk(ctx);
}

void autoSteps(CommandContext& ctx, int argc, char** argv)
{
  ConsoleIo& out = *ctx.console;
  if (argc != 3) {
    printAutoUsage(ctx);
    return;
  }
  uint32_t value = 0;
  if (!StrUtil::parseU32Decimal(argv[2], &value) || value > PROXIMITY_LOCK_STEP_MAX_MS ||
      (value % PROXIMITY_LOCK_STEP_UNIT_MS) != 0) {
    out.printf("ERR invalid_arg field=lock_step_ms range=%u..%u step=%u\r\n",
               static_cast<unsigned>(PROXIMITY_LOCK_STEP_MIN_MS),
               static_cast<unsigned>(PROXIMITY_LOCK_STEP_MAX_MS),
               static_cast<unsigned>(PROXIMITY_LOCK_STEP_UNIT_MS));
    return;
  }
  AutoConfig cfg = ctx.proximity->config();
  cfg.lock_step_ms = static_cast<uint16_t>(value);
  if (!applyAutoConfig(ctx, cfg)) {
    return;
  }
  printAutoOk(ctx);
}

void autoReset(CommandContext& ctx, int argc, char** argv)
{
  (void)argv;
  if (argc != 2) {
    printAutoUsage(ctx);
    return;
  }
  if (!applyAutoConfig(ctx, AutoConfigRepository::defaults())) {
    return;
  }
  printAutoOk(ctx);
}

void cmdAuto(int argc, char** argv, CommandContext& ctx)
{
  if (ctx.proximity == nullptr) {
    ctx.console->print("ERR proximity_unavailable\r\n");
    return;
  }
  if (argc == 1 || StrUtil::equalsIgnoreCase(argv[1], "show")) {
    if (argc > 2) {
      printAutoUsage(ctx);
      return;
    }
    printAutoOk(ctx);
    return;
  }
  if (StrUtil::equalsIgnoreCase(argv[1], "unlock")) {
    autoUnlock(ctx, argc, argv);
    return;
  }
  if (StrUtil::equalsIgnoreCase(argv[1], "lock")) {
    autoLock(ctx, argc, argv);
    return;
  }
  if (StrUtil::equalsIgnoreCase(argv[1], "enable")) {
    autoEnable(ctx, argc, argv);
    return;
  }
  if (StrUtil::equalsIgnoreCase(argv[1], "range")) {
    autoRange(ctx, argc, argv);
    return;
  }
  if (StrUtil::equalsIgnoreCase(argv[1], "cooldown")) {
    autoCooldown(ctx, argc, argv);
    return;
  }
  if (StrUtil::equalsIgnoreCase(argv[1], "timeout")) {
    autoTimeout(ctx, argc, argv);
    return;
  }
  if (StrUtil::equalsIgnoreCase(argv[1], "samples")) {
    autoSamples(ctx, argc, argv);
    return;
  }
  if (StrUtil::equalsIgnoreCase(argv[1], "far-samples")) {
    autoFarSamples(ctx, argc, argv);
    return;
  }
  if (StrUtil::equalsIgnoreCase(argv[1], "steps")) {
    autoSteps(ctx, argc, argv);
    return;
  }
  if (StrUtil::equalsIgnoreCase(argv[1], "reset")) {
    autoReset(ctx, argc, argv);
    return;
  }
  printAutoUsage(ctx);
}

}  // namespace

void registerAutoCommands(CommandTable& table)
{
  table.add({"auto",
             "  auto show | enable on|off | unlock/lock on|off ... | range/cooldown/timeout/samples/far-samples/steps/reset",
             "查看与配置接近自动化（总开关默认关闭）", cmdAuto});
}
