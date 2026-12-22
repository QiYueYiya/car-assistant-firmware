#include "Commands.h"

#include <Arduino.h>

#include <BydControl.h>

#include "../ConsoleIo.h"
#include "../../ble/PhoneLink.h"
#include "../../platform/ResetControl.h"
#include "../../service/ControlService.h"
#include "../../service/ProximityService.h"
#include "../../storage/AutoConfigRepository.h"
#include "../../storage/KeyRepository.h"
#include "../../util/Names.h"

namespace {

void cmdStatus(int argc, char** argv, CommandContext& ctx)
{
  (void)argv;
  if (argc != 1) {
    ctx.console->print("ERR invalid_arg usage=status\r\n");
    return;
  }
  const int64_t now = static_cast<int64_t>(millis());
  const AutoConfig& autoCfg = ctx.proximity->config();
  ctx.console->printf(
      "OK status version=%s lib=%s begun=%u state=%s busy=%u family=%s legacy=%u dk=%u port=%s "
      "uptime_ms=%lu heap=%lu sketch=%lu flash=%lu reset=%s "
      "bonds=%u phone=%s pair=%s adv=%s rssi=%d zone=%s auto_enabled=%u auto_unlock=%u auto_lock=%u "
      "auto_state=%s auto_detail=%s auto_cooldown_s=%d phone_drop=%lu auto_drop=%lu\r\n",
      CONSOLE_APP_VERSION, BYD_CONTROL_VERSION_STRING, ctx.control->started() ? 1u : 0u,
      stateName(ctx.control->state()), ctx.control->busy() ? 1u : 0u, keyFamilyName(ctx.keys->family()),
      ctx.keys->hasLegacy() ? 1u : 0u, ctx.keys->hasDk() ? 1u : 0u,
      ConsoleIo::portName(ctx.console->activePort()), static_cast<unsigned long>(millis()),
      static_cast<unsigned long>(ESP.getFreeHeap()), static_cast<unsigned long>(ESP.getSketchSize()),
      static_cast<unsigned long>(ESP.getFlashChipSize()), ResetControl::resetReasonName(),
      static_cast<unsigned>(ctx.phone->bondCount()), ctx.phone->phoneStateName(), ctx.phone->pairModeName(),
      ctx.phone->advModeName(), ctx.phone->primaryRssi(), ctx.proximity->zoneName(),
      static_cast<unsigned>(autoCfg.auto_enabled), static_cast<unsigned>(autoCfg.auto_unlock),
      static_cast<unsigned>(autoCfg.auto_lock), ctx.proximity->stateName(), ctx.proximity->detail(now),
      ctx.proximity->cooldownSeconds(now), static_cast<unsigned long>(ctx.phone->droppedEvents()),
      static_cast<unsigned long>(ctx.proximity->droppedEvents()));
}

void cmdResult(int argc, char** argv, CommandContext& ctx)
{
  (void)argv;
  if (argc != 1) {
    ctx.console->print("ERR invalid_arg usage=result\r\n");
    return;
  }
  if (!ctx.control->hasLastResult()) {
    ctx.console->print("ERR no_result\r\n");
    return;
  }
  const BydResultInfo& r = ctx.control->lastResult();
  ctx.console->printf(
      "OK result cmd=0x%02X result=%s reason=%s reject=%u verdict=%s lock=%s elapsed_ms=%lu "
      "ac_attempted=%u ac_result=%s\r\n",
      static_cast<unsigned>(r.command), resultName(r.result), reasonName(r.reason),
      static_cast<unsigned>(r.reject_code), verdictName(r.verdict), lockStateName(r.lock_state),
      static_cast<unsigned long>(r.elapsed_ms), r.ac_attempted ? 1u : 0u,
      r.ac_attempted ? resultName(r.ac_result) : "none");
}

}  // namespace

void registerStateCommands(CommandTable& table)
{
  table.add({"status", "  status", "查看库、密钥、蓝牙与接近自动化状态", cmdStatus});
  table.add({"result", "  result", "查看最近一次控车结果", cmdResult});
}
