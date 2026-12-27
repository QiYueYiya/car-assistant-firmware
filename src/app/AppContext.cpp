#include "AppContext.h"

#include <string.h>

#include <Arduino.h>
#include <esp_timer.h>

#include "app_config.h"
#include "console_config.h"
#include "console/CommandParser.h"
#include "console/commands/Commands.h"
#include "platform/ResetControl.h"
#include "util/Names.h"
#include "util/Str.h"

namespace {

int64_t monoMs()
{
  return esp_timer_get_time() / 1000;
}

}  // namespace

AppContext::AppContext()
    : keys_(nvs_, control_.byd()),
      logger_(console_),
      autoConfig_(nvs_),
      ota_(otaBackend_),
      scanner_(phone_),
      proximity_(phone_, control_, autoConfig_, scanner_),
      remote_(RemoteApiService::Deps{&control_, &keys_, &autoConfig_, &logger_, &phone_, &proximity_, &appGatt_,
                                     &otaGatt_, &ota_})
{
}

void AppContext::begin()
{
  console_.begin();
  console_.setLineHandler(&AppContext::onLine, this);

  delay(CONSOLE_BOOT_DELAY_MS);
  console_.printf("%s %s (BydControl %s)\r\n", CONSOLE_APP_NAME, CONSOLE_APP_VERSION, BYD_CONTROL_VERSION_STRING);
  console_.print("type 'help' for commands\r\n");

  if (nvs_.begin()) {
    keys_.restoreAll();
    const bool autoLoaded = autoConfig_.load();
    logger_.info("storage", "keys restored legacy=%u dk=%u family=%s auto_cfg=%s%s",
                 keys_.hasLegacy() ? 1u : 0u, keys_.hasDk() ? 1u : 0u, keyFamilyName(keys_.family()),
                 autoLoaded ? "loaded" : "defaults", autoLoaded ? "" : "(auto_enabled=0)");
  } else {
    logger_.error("storage", "nvs begin failed; key and auto config persistence unavailable");
  }

  // PhoneLink 必须先初始化 BLE：BydControl 的 BydEsp32BleLink 会复用已初始化的协议栈。
  // 自定义 GATT 服务与 bond_id 存储必须在 begin() 前设置，服务在 server.start() 之前注册。
  phone_.attachStorage(&nvs_);
  phone_.setAppServices(&appGatt_, &otaGatt_);
  phone_.begin();
  if (phone_.started()) {
    logger_.info("phone", "ble ready name=%s bonds=%u mode=%s", phone_.deviceName(),
                 static_cast<unsigned>(phone_.bondCount()), phone_.pairModeName());
    scanner_.begin();
  } else {
    logger_.error("phone", "ble init failed; pairing and proximity disabled");
  }

  if (control_.start()) {
    logger_.info("control", "byd begin ok");
  } else {
    logger_.error("control", "byd begin failed");
  }

  proximity_.begin();
  remote_.begin();

  registerKeyCommands(commands_);
  registerControlCommands(commands_);
  registerStateCommands(commands_);
  registerSysCommands(commands_);
  registerPairCommands(commands_);
  registerAutoCommands(commands_);
  registerStayCommands(commands_);

  cmdCtx_.console = &console_;
  cmdCtx_.control = &control_;
  cmdCtx_.keys = &keys_;
  cmdCtx_.nvs = &nvs_;
  cmdCtx_.logger = &logger_;
  cmdCtx_.table = &commands_;
  cmdCtx_.phone = &phone_;
  cmdCtx_.proximity = &proximity_;
}

void AppContext::onLine(const char* line, void* ctx)
{
  static_cast<AppContext*>(ctx)->handleLine(line);
}

void AppContext::handleLine(const char* line)
{
  char buffer[CONSOLE_LINE_CAPACITY];
  const size_t len = strlen(line);
  if (len >= sizeof(buffer)) {
    console_.print("ERR line_too_long\r\n");
    return;
  }
  memcpy(buffer, line, len + 1u);

  char* argv[CommandParser::kMaxArgs] = {};
  const int argc = CommandParser::tokenize(buffer, argv, CommandParser::kMaxArgs);
  if (argc < 0) {
    console_.printf("ERR too_many_args max=%d\r\n", CommandParser::kMaxArgs);
    return;
  }
  if (argc == 0) {
    return;
  }

  const CommandDef* def = commands_.find(argv[0]);
  if (def == nullptr) {
    console_.printf("ERR unknown_command command=%s\r\n", argv[0]);
    return;
  }
  if (phone_.confirmationPending() && !consoleAllowedDuringConfirm(argc, argv)) {
    console_.printf("ERR busy reason=confirm_busy command=%s\r\n", argv[0]);
    return;
  }
  if (remote_.otaLocked() && !consoleAllowedDuringOta(argc, argv)) {
    console_.printf("ERR busy reason=ota_busy command=%s\r\n", argv[0]);
    return;
  }
  def->handler(argc, argv, cmdCtx_);
}

// OTA 会话（receiving/finished）期间只允许只读查询与日志级别命令
bool AppContext::consoleAllowedDuringOta(int argc, char** argv) const
{
  if (argc <= 0 || argv == nullptr || argv[0] == nullptr) {
    return true;
  }
  const char* cmd = argv[0];
  if (StrUtil::equalsIgnoreCase(cmd, "help") || StrUtil::equalsIgnoreCase(cmd, "status") ||
      StrUtil::equalsIgnoreCase(cmd, "result") || StrUtil::equalsIgnoreCase(cmd, "log")) {
    return true;
  }
  if (StrUtil::equalsIgnoreCase(cmd, "pair")) {
    return argc == 1 || (argc == 2 && StrUtil::equalsIgnoreCase(argv[1], "status"));
  }
  if (StrUtil::equalsIgnoreCase(cmd, "bond")) {
    return argc == 2 &&
           (StrUtil::equalsIgnoreCase(argv[1], "list") || StrUtil::equalsIgnoreCase(argv[1], "show"));
  }
  if (StrUtil::equalsIgnoreCase(cmd, "key")) {
    return argc == 2 && StrUtil::equalsIgnoreCase(argv[1], "show");
  }
  if (StrUtil::equalsIgnoreCase(cmd, "auto")) {
    return argc == 1 || (argc == 2 && StrUtil::equalsIgnoreCase(argv[1], "show"));
  }
  if (StrUtil::equalsIgnoreCase(cmd, "family")) {
    return argc == 1;
  }
  return false;
}

// 配对确认期间（NimBLE 宿主任务同步等待 BOOT）只允许不调用 BLE API 的查询/停止命令
bool AppContext::consoleAllowedDuringConfirm(int argc, char** argv) const
{
  if (argc <= 0 || argv == nullptr || argv[0] == nullptr) {
    return true;
  }
  const char* cmd = argv[0];
  if (StrUtil::equalsIgnoreCase(cmd, "help") || StrUtil::equalsIgnoreCase(cmd, "status") ||
      StrUtil::equalsIgnoreCase(cmd, "result") || StrUtil::equalsIgnoreCase(cmd, "log")) {
    return true;
  }
  if (StrUtil::equalsIgnoreCase(cmd, "pair")) {
    return argc == 1 ||
           (argc == 2 && (StrUtil::equalsIgnoreCase(argv[1], "status") ||
                          StrUtil::equalsIgnoreCase(argv[1], "stop")));
  }
  if (StrUtil::equalsIgnoreCase(cmd, "bond")) {
    return argc == 2 &&
           (StrUtil::equalsIgnoreCase(argv[1], "list") || StrUtil::equalsIgnoreCase(argv[1], "show"));
  }
  if (StrUtil::equalsIgnoreCase(cmd, "key")) {
    return argc == 2 && StrUtil::equalsIgnoreCase(argv[1], "show");
  }
  if (StrUtil::equalsIgnoreCase(cmd, "auto")) {
    return argc == 1 || (argc == 2 && StrUtil::equalsIgnoreCase(argv[1], "show"));
  }
  if (StrUtil::equalsIgnoreCase(cmd, "family")) {
    return argc == 1;
  }
  return false;
}

void AppContext::flushEvents()
{
  ControlEvent event;
  while (control_.takeEvent(&event)) {
    remote_.onControlEvent(event);
    if (event.kind == ControlEvent::KindResult) {
      const BydResultInfo& r = event.result;
      if (r.ac_attempted) {
        console_.printf(
            "EV result cmd=0x%02X result=%s reason=%s reject=%u verdict=%s lock=%s elapsed_ms=%lu "
            "ac_attempted=1 ac_result=%s\r\n",
            static_cast<unsigned>(r.command), resultName(r.result), reasonName(r.reason),
            static_cast<unsigned>(r.reject_code), verdictName(r.verdict), lockStateName(r.lock_state),
            static_cast<unsigned long>(r.elapsed_ms), resultName(r.ac_result));
      } else {
        console_.printf(
            "EV result cmd=0x%02X result=%s reason=%s reject=%u verdict=%s lock=%s elapsed_ms=%lu\r\n",
            static_cast<unsigned>(r.command), resultName(r.result), reasonName(r.reason),
            static_cast<unsigned>(r.reject_code), verdictName(r.verdict), lockStateName(r.lock_state),
            static_cast<unsigned long>(r.elapsed_ms));
      }
    } else if (event.kind == ControlEvent::KindLockState) {
      const BydLockStateInfo& l = event.lock;
      console_.printf(
          "EV lockstate state=%s valid=%u stable=%u reason=%s reports=%u ignored=%u elapsed_ms=%lu\r\n",
          lockStateName(l.state), l.valid ? 1u : 0u, l.stable ? 1u : 0u, reasonName(l.reason),
          static_cast<unsigned>(l.reports), static_cast<unsigned>(l.ignored),
          static_cast<unsigned long>(l.elapsed_ms));
    } else if (logger_.level() >= Logger::kDebug) {
      console_.printf("EV progress stage=%s elapsed_ms=%lu\r\n", stageName(event.progress.stage),
                      static_cast<unsigned long>(event.progress.elapsed_ms));
    }
  }
}

void AppContext::flushPhoneEvents()
{
  PhoneEvent event;
  while (phone_.takeEvent(&event)) {
    remote_.onPhoneEvent(event);
    switch (event.kind) {
      case PhoneEventKind::Mode:
        console_.printf("EV pair mode=%s bonds=%lu\r\n", event.text,
                        static_cast<unsigned long>(event.value));
        break;
      case PhoneEventKind::PairPrompt:
        console_.printf(
            "EV pair state=confirm passkey=%06u timeout_s=%u handle=%u action=click_boot\r\n",
            static_cast<unsigned>(event.passkey), static_cast<unsigned>(event.timeoutSec),
            static_cast<unsigned>(event.handle));
        break;
      case PhoneEventKind::PairResult:
        console_.printf("EV pair state=%s ok=%u reason=%s addr=%s bonds=%lu\r\n",
                        event.ok ? "paired" : "failed", event.ok ? 1u : 0u, event.text, event.addr,
                        static_cast<unsigned long>(event.value));
        break;
      case PhoneEventKind::Linked:
        console_.printf("EV phone state=%s handle=%u addr=%s reason=%lu\r\n",
                        event.ok ? "linked" : "unlinked", static_cast<unsigned>(event.handle), event.addr,
                        static_cast<unsigned long>(event.value));
        break;
      case PhoneEventKind::Auth:
        console_.printf("EV phone state=%s handle=%u addr=%s bonds=%lu reason=%s\r\n",
                        event.ok ? "auth_ok" : "auth_failed", static_cast<unsigned>(event.handle),
                        event.addr, static_cast<unsigned long>(event.value),
                        event.ok ? "none" : event.text);
        break;
      case PhoneEventKind::Hid:
        console_.printf("EV phone state=%s handle=%u addr=%s\r\n",
                        event.ok ? "hid_ready" : "hid_lost", static_cast<unsigned>(event.handle),
                        event.addr);
        break;
      case PhoneEventKind::App:
        console_.printf("EV phone state=%s handle=%u addr=%s bond_id=%lu hid=%u\r\n",
                        event.ok ? "app_open" : "app_closed", static_cast<unsigned>(event.handle),
                        event.addr, static_cast<unsigned long>(event.value),
                        event.hidReady ? 1u : 0u);
        break;
      case PhoneEventKind::Error:
      default:
        console_.printf("EV phone state=error reason=%s\r\n", event.text);
        break;
    }
  }
}

void AppContext::flushProximityEvents()
{
  ProximityEvent event;
  while (proximity_.takeEvent(&event)) {
    remote_.onProximityEvent(event);
    switch (event.kind) {
      case ProximityEventKind::Queued:
        console_.printf(
            "EV auto state=queued action=%s rssi=%d signal_loss=%u retries=%u\r\n",
            event.action, event.rssi, event.signalLoss ? 1u : 0u,
            static_cast<unsigned>(event.retries));
        break;
      case ProximityEventKind::Result:
        console_.printf(
            "EV auto state=%s action=%s result=%s reason=%s rssi=%d signal_loss=%u "
            "retries=%u\r\n",
            event.ok ? "confirmed" : "failed", event.action,
            resultName(static_cast<BydResult>(event.result)),
            reasonName(static_cast<BydReason>(event.reason)), event.rssi,
            event.signalLoss ? 1u : 0u, static_cast<unsigned>(event.retries));
        break;
      case ProximityEventKind::Retrying:
        console_.printf(
            "EV auto state=retrying action=%s retries=%u delay_ms=%u rssi=%d signal_loss=%u "
            "reason=%s\r\n",
            event.action, static_cast<unsigned>(event.retries), static_cast<unsigned>(event.delayMs),
            event.rssi, event.signalLoss ? 1u : 0u, event.text);
        break;
      case ProximityEventKind::Aborted:
        console_.printf(
            "EV auto state=aborted action=%s retries=%u rssi=%d signal_loss=%u reason=%s\r\n",
            event.action, static_cast<unsigned>(event.retries), event.rssi,
            event.signalLoss ? 1u : 0u, event.text);
        break;
      case ProximityEventKind::SignalLost:
        console_.printf("EV auto state=signal_lost rssi=%d\r\n", event.rssi);
        break;
      case ProximityEventKind::Info:
      default:
        console_.printf("EV auto state=info reason=%s\r\n", event.text);
        break;
    }
  }
}

void AppContext::flushOtaEvents()
{
  OtaEvent event;
  while (ota_.takeEvent(&event)) {
    switch (event.kind) {
      case OtaEventKind::Started:
        console_.printf("EV ota state=started session=%lu size=%lu chunk_max=%u window=%lu\r\n",
                        static_cast<unsigned long>(event.sessionId), static_cast<unsigned long>(event.size),
                        static_cast<unsigned>(event.chunkMax), static_cast<unsigned long>(event.window));
        break;
      case OtaEventKind::Progress:
        console_.printf("EV ota state=progress session=%lu received=%lu written=%lu size=%lu\r\n",
                        static_cast<unsigned long>(event.sessionId), static_cast<unsigned long>(event.received),
                        static_cast<unsigned long>(event.written), static_cast<unsigned long>(event.size));
        break;
      case OtaEventKind::Done:
        console_.printf("EV ota state=done session=%lu size=%lu verified=%u\r\n",
                        static_cast<unsigned long>(event.sessionId), static_cast<unsigned long>(event.size),
                        static_cast<unsigned>(event.verified));
        break;
      case OtaEventKind::Error:
        console_.printf("EV ota state=error session=%lu reason=%s\r\n",
                        static_cast<unsigned long>(event.sessionId), event.reason);
        break;
      case OtaEventKind::Aborted:
      default:
        console_.printf("EV ota state=aborted session=%lu reason=%s\r\n",
                        static_cast<unsigned long>(event.sessionId), event.reason);
        break;
    }
    remote_.onOtaEvent(event);
  }
}

void AppContext::loop()
{
  // 配对确认回调运行在 NimBLE 宿主任务并同步等待 BOOT；期间主循环不得调用任何 BLE API，
  // 只保留串口输入（白名单）、BOOT 轮询与串口/事件输出。
  if (phone_.confirmationPending()) {
    console_.poll();
    phone_.poll();
    flushPhoneEvents();
    delay(CONSOLE_IDLE_DELAY_MS);
    return;
  }

  console_.poll();
  control_.poll();
  phone_.poll();
  const int64_t now = monoMs();
  remote_.poll(now);
  const bool scanPaused = phone_.pairingWindowActive() || phone_.confirmationPending() || control_.busy() ||
                          proximity_.inFlight() || remote_.otaLocked();
  scanner_.poll(now, scanPaused);
  proximity_.poll();
  flushEvents();
  flushPhoneEvents();
  flushProximityEvents();
  flushOtaEvents();
  appGatt_.flushEvents();
  otaGatt_.flushEvents();
  if (remote_.takeRebootDue()) {
    // 尽可能把尚未发出的响应/事件交给协议栈后再重启
    flushEvents();
    flushPhoneEvents();
    flushProximityEvents();
    flushOtaEvents();
    appGatt_.flushEvents(AppGattService::kEventQueueDepth);
    otaGatt_.flushEvents(OtaGattService::kEventQueueDepth);
    console_.flush();
    delay(30);
    ResetControl::rebootNow();
  }
  const bool busy = console_.hasInput() || phone_.hasPendingWork() || appGatt_.hasPendingInput() ||
                    otaGatt_.hasPendingInput();
  if (busy) {
    // 有积压工作时立即进入下一轮，但仍让出一次时间片避免饿死 IDLE/看门狗
    yield();
  } else {
    delay(CONSOLE_IDLE_DELAY_MS);
  }
}
