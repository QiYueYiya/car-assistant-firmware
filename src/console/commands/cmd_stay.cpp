#include "Commands.h"

#include <stdint.h>

#include <esp_timer.h>

#include "../ConsoleIo.h"
#include "../../service/ProximityService.h"
#include "../../util/Str.h"

namespace {

void printStayStatus(CommandContext& ctx)
{
  const int64_t now = esp_timer_get_time() / 1000;
  ctx.console->printf("OK stay active=%u remaining_sec=%lu minutes=%u\r\n",
                      ctx.proximity->stayActive(now) ? 1u : 0u,
                      static_cast<unsigned long>(ctx.proximity->stayRemainingSec(now)),
                      static_cast<unsigned>(ctx.proximity->stayMinutes()));
}

}  // namespace

void registerStayCommands(CommandTable& table)
{
  auto handler = [](int argc, char** argv, CommandContext& ctx) {
    ConsoleIo& out = *ctx.console;
    if (ctx.proximity == nullptr) {
      out.print("ERR proximity_unavailable\r\n");
      return;
    }
    const int64_t now = esp_timer_get_time() / 1000;
    if (argc == 1 || (argc == 2 && StrUtil::equalsIgnoreCase(argv[1], "status"))) {
      if (argc > 2) {
        out.print("ERR invalid_arg usage=stay [on [minutes] | off | status]\r\n");
        return;
      }
      printStayStatus(ctx);
      return;
    }
    if (StrUtil::equalsIgnoreCase(argv[1], "on")) {
      if (argc > 3) {
        out.print("ERR invalid_arg usage=stay on [minutes]\r\n");
        return;
      }
      uint32_t minutes = ctx.proximity->stayMinutes();
      if (argc == 3) {
        if (!StrUtil::parseU32Decimal(argv[2], &minutes) ||
            minutes < PROXIMITY_STAY_MIN_MINUTES || minutes > PROXIMITY_STAY_MAX_MINUTES) {
          out.printf("ERR invalid_arg field=stay_minutes range=%u..%u\r\n",
                     static_cast<unsigned>(PROXIMITY_STAY_MIN_MINUTES),
                     static_cast<unsigned>(PROXIMITY_STAY_MAX_MINUTES));
          return;
        }
      }
      const char* why = nullptr;
      if (!ctx.proximity->setStay(true, static_cast<uint16_t>(minutes), now, &why)) {
        out.printf("ERR invalid_arg reason=%s\r\n", why != nullptr ? why : "stay_failed");
        return;
      }
      printStayStatus(ctx);
      return;
    }
    if (StrUtil::equalsIgnoreCase(argv[1], "off")) {
      if (argc != 2) {
        out.print("ERR invalid_arg usage=stay off\r\n");
        return;
      }
      const char* why = nullptr;
      if (!ctx.proximity->setStay(false, 0, now, &why)) {
        out.printf("ERR invalid_arg reason=%s\r\n", why != nullptr ? why : "stay_failed");
        return;
      }
      printStayStatus(ctx);
      return;
    }
    out.print("ERR invalid_arg usage=stay [on [minutes] | off | status]\r\n");
  };
  table.add({"stay", "  stay [on [minutes] | off | status]", "临时驻留：暂停自动解锁/锁车/失联锁车与自动空调", handler});
}
