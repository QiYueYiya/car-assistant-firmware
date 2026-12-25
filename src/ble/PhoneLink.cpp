#include "PhoneLink.h"

#include <stdio.h>
#include <string.h>

#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "ble/AppGattService.h"
#include "ble/OtaGattService.h"
#include "console/Logger.h"
#include "console_config.h"
#include "storage/NvsStore.h"
#include "util/Hex.h"
#include "util/Str.h"

// Arduino-ESP32 4.0 的 BLEServer 连接快照不会自动刷新 RSSI；
// NimBLE 的 ble_gap_conn_rssi 正是 BLEConnInfoImpl::fromDesc() 读取 RSSI 的底层调用。
extern "C" int ble_gap_conn_rssi(uint16_t conn_handle, int8_t* out_rssi);

namespace {

constexpr uint16_t kHidAppearance = 0x03C0;
constexpr const char* kBondMapNvsKey = "bondmap";
constexpr uint32_t kBondMapMagic = 0x42494431u;  // "BID1"
constexpr uint16_t kBondMapVersion = 1;
constexpr size_t kBondMapEntries = 3;
constexpr size_t kBondMapBlobLen = 9 + kBondMapEntries * 10;

// 与参考固件 pppos-probe 一致的最小消费者控制 HID Report Map（25 字节，Report ID 1）
const uint8_t kHidReportMap[] = {
    0x05, 0x0C,        // Usage Page (Consumer)
    0x09, 0x01,        // Usage (Consumer Control)
    0xA1, 0x01,        // Collection (Application)
    0x85, 0x01,        // Report ID (1)
    0x15, 0x00,        // Logical Minimum (0)
    0x26, 0xFF, 0x00,  // Logical Maximum (255)
    0x19, 0x00,        // Usage Minimum (0, no control)
    0x2A, 0xFF, 0x00,  // Usage Maximum (255, includes common media controls)
    0x75, 0x08,        // Report Size (8 bits)
    0x95, 0x01,        // Report Count (1)
    0x81, 0x00,        // Input (Data, Array, Absolute)
    0xC0,              // End Collection
};
static_assert(sizeof(kHidReportMap) == 25, "Unexpected HID report map length");

int64_t nowMs()
{
  return esp_timer_get_time() / 1000;
}

void copyText(char* dst, size_t cap, const char* src)
{
  if (dst == nullptr || cap == 0) {
    return;
  }
  if (src == nullptr) {
    dst[0] = '\0';
    return;
  }
  strncpy(dst, src, cap - 1);
  dst[cap - 1] = '\0';
}

// 避免在热路径/回调里构造 Arduino String：BTAddress 内部为 LSB-first，
// 显示顺序与 BTAddress::toString(true) 一致（MSB-first）。
void formatAddr(const BTAddress& addr, char out[18])
{
  if (out == nullptr) {
    return;
  }
  const uint8_t* d = addr.data();
  snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", d[5], d[4], d[3], d[2], d[1], d[0]);
}

bool addrEqualsString(const char* cachedAddr, const char* text)
{
  if (cachedAddr == nullptr || cachedAddr[0] == '\0' || text == nullptr || text[0] == '\0') {
    return false;
  }
  return StrUtil::equalsIgnoreCase(cachedAddr, text);
}

void putU16Le(uint8_t* out, uint16_t value)
{
  out[0] = static_cast<uint8_t>(value & 0xFFu);
  out[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

uint16_t getU16Le(const uint8_t* in)
{
  return static_cast<uint16_t>(in[0]) | static_cast<uint16_t>(static_cast<uint16_t>(in[1]) << 8);
}

}  // namespace

PhoneLink::PhoneLink() = default;

PhoneLink::~PhoneLink()
{
  if (confirmPending_.load()) {
    confirmCancel_.store(true);
  }
}

void PhoneLink::buildDeviceName()
{
  const uint64_t mac = ESP.getEfuseMac();
  const uint16_t suffix = static_cast<uint16_t>(mac & 0xFFFFu);
  snprintf(name_, sizeof(name_), "%s%04X", CONSOLE_PHONE_NAME_PREFIX, static_cast<unsigned>(suffix));
}

void PhoneLink::begin()
{
  if (started_) {
    return;
  }
  boot_.begin();
  buildDeviceName();
  loadBondMap();
  if (!beginBle()) {
    emitError("ble_init_failed");
    return;
  }

  refreshBonds();
  if (bonds_.empty()) {
    // 无绑定启动：开放有限时长的首次配对窗口，窗口结束后需显式 pair start 重开
    pairingWindow_.store(true);
    pairingDeadlineMs_ = nowMs() + static_cast<int64_t>(CONSOLE_PHONE_PAIR_WINDOW_DEFAULT_S) * 1000;
  } else {
    pairingWindow_.store(false);
    pairingDeadlineMs_ = 0;
  }
  started_ = true;
  reconcileAdvertising(nowMs());
}

bool PhoneLink::beginBle()
{
  if (!BLE.isInitialized()) {
    if (!BLE.begin(name_)) {
      return false;
    }
    bleOwned_ = true;
  } else {
    bleOwned_ = false;
  }

  server_ = BLE.createServer();
  if (!server_) {
    return false;
  }
  setupSecurity();
  setupServerCallbacks();

  if (!buildHid()) {
    return false;
  }
  // 自定义服务必须在 server.start() 与广播之前注册，保证 GATT 表完整。
  if (appGatt_ != nullptr && !appGatt_->attach(server_, name_)) {
    return false;
  }
  if (otaGatt_ != nullptr && !otaGatt_->attach(server_)) {
    return false;
  }
  if (!server_.start()) {
    return false;
  }
  serverStarted_ = true;

  adv_ = BLE.getAdvertising();
  if (!adv_) {
    return false;
  }
  // 对齐参考固件：主广播只携带 flags + 0x1812 + Appearance + 完整设备名（31 字节内），
  // 不加入 128 位自定义 UUID，不依赖扫描响应。
  adv_.reset();
  adv_.setName(name_);
  adv_.setAppearance(kHidAppearance);
  adv_.addServiceUUID(BLEUUID::from16(0x1812));
  adv_.setScanResponse(false);
  adv_.setType(BLEAdvType::ConnectableScannable);
  return true;
}

bool PhoneLink::buildHid()
{
  hid_ = std::make_unique<BLEHIDDevice>(server_);
  if (!hid_ || !(*hid_)) {
    return false;
  }
  hid_->manufacturer("BYD");
  hid_->pnp(0x02, 0x0E5, 0x0001, 0x0100);
  hid_->hidInfo(0x00, 0x03);  // RemoteWake | NormallyConnectable
  hid_->reportMap(kHidReportMap, static_cast<uint16_t>(sizeof(kHidReportMap)));

  inputReport_ = hid_->inputReport(1);
  if (!inputReport_) {
    return false;
  }
  const uint8_t initialReport[1] = {0x00};
  inputReport_.setValue(initialReport, sizeof(initialReport));

  // HOGP：报告映射与输入报告要求认证后访问，电量要求加密访问；其余枚举特征保持开放。
  const BLEUUID reportMapUuid = BLEUUID::from16(0x2A4B);
  const BLEUUID inputReportUuid = BLEUUID::from16(0x2A4D);
  const BLEUUID batteryLevelUuid = BLEUUID::from16(0x2A19);
  for (BLECharacteristic chr : hid_->hidService().getCharacteristics()) {
    if (chr.getUUID() == reportMapUuid || chr.getUUID() == inputReportUuid) {
      chr.setPermissions(BLEPermission::ReadAuthenticated);
    }
  }
  for (BLECharacteristic chr : hid_->batteryService().getCharacteristics()) {
    if (chr.getUUID() == batteryLevelUuid) {
      chr.setPermissions(BLEPermission::ReadEncrypted);
    }
  }
  return true;
}

void PhoneLink::setupSecurity()
{
  security_ = BLE.getSecurity();
  if (!security_) {
    return;
  }
  security_.setIOCapability(BLEIOCapability::DisplayYesNo);
  security_.setAuthenticationMode(true, true, true);
  security_.setInitiatorKeys(BLESecurity::KeyDist::EncKey | BLESecurity::KeyDist::IdKey);
  security_.setResponderKeys(BLESecurity::KeyDist::EncKey | BLESecurity::KeyDist::IdKey);
  security_.setKeySize(16);
  security_.setForceAuthentication(true);
  security_.onSecurityRequest([this](const BLEConnInfo&) {
    return pairingWindow_.load() && !confirmPending_.load() && !otaBusy_.load();
  });
  security_.onConfirmPassKey([this](const BLEConnInfo& conn, uint32_t passKey) {
    return onConfirmPassKey(conn, passKey);
  });
  security_.onAuthenticationComplete([this](const BLEConnInfo& conn, bool success) {
    onAuthComplete(conn, success);
  });
}

void PhoneLink::setupServerCallbacks()
{
  server_.onConnect([this](BLEServer&, const BLEConnInfo& conn) { onServerConnect(conn); });
  server_.onDisconnect([this](BLEServer&, const BLEConnInfo& conn, uint8_t reason) {
    onServerDisconnect(conn, reason);
  });
  server_.advertiseOnDisconnect(false);
}

void PhoneLink::onServerConnect(const BLEConnInfo& conn)
{
  RawEvent event;
  event.kind = RawConnect;
  event.handle = conn.getHandle();
  formatAddr(conn.getAddress(), event.addr);
  pushRaw(event);
}

void PhoneLink::onServerDisconnect(const BLEConnInfo& conn, uint8_t reason)
{
  RawEvent event;
  event.kind = RawDisconnect;
  event.handle = conn.getHandle();
  event.reason = reason;
  const BTAddress id = conn.getIdAddress();
  formatAddr((id && !id.isZero()) ? id : conn.getAddress(), event.addr);
  pushRaw(event);
}

void PhoneLink::onAuthComplete(const BLEConnInfo& conn, bool success)
{
  RawEvent event;
  event.kind = RawAuthComplete;
  event.handle = conn.getHandle();
  event.status = success ? 1 : 0;
  event.flags = static_cast<uint8_t>((conn.isEncrypted() ? 1u : 0u) | (conn.isBonded() ? 2u : 0u) |
                                     (conn.isAuthenticated() ? 4u : 0u));
  const BTAddress id = conn.getIdAddress();
  formatAddr((id && !id.isZero()) ? id : conn.getAddress(), event.addr);
  pushRaw(event);
}

bool PhoneLink::onConfirmPassKey(const BLEConnInfo& conn, uint32_t passKey)
{
  // 数值比较确认必须在显式配对窗口内进行；窗口外直接拒绝，避免任意未认证设备
  // 反复触发本回调阻塞 NimBLE 宿主任务。配对窗口由串口/APP 显式开启且时长有界。
  if (!started_ || !pairingWindow_.load()) {
    RawEvent reject;
    reject.kind = RawConfirmReject;
    reject.reason = RejectNotInWindow;
    reject.handle = conn.getHandle();
    reject.passkey = passKey;
    pushRaw(reject);
    return false;
  }
  if (otaBusy_.load()) {
    RawEvent reject;
    reject.kind = RawConfirmReject;
    reject.reason = RejectBusy;
    reject.handle = conn.getHandle();
    reject.passkey = passKey;
    pushRaw(reject);
    return false;
  }
  if (bondCount_.load() >= CONSOLE_PHONE_MAX_BONDS) {
    RawEvent reject;
    reject.kind = RawConfirmReject;
    reject.reason = RejectStoreFull;
    reject.handle = conn.getHandle();
    reject.passkey = passKey;
    pushRaw(reject);
    return false;
  }

  confirmClicked_.store(false);
  confirmCancel_.store(false);
  bool expected = false;
  if (!confirmPending_.compare_exchange_strong(expected, true)) {
    RawEvent reject;
    reject.kind = RawConfirmReject;
    reject.reason = RejectBusy;
    reject.handle = conn.getHandle();
    reject.passkey = passKey;
    pushRaw(reject);
    return false;
  }
  if (!started_) {
    confirmPending_.store(false);
    RawEvent reject;
    reject.kind = RawConfirmReject;
    reject.reason = RejectNotInWindow;
    reject.handle = conn.getHandle();
    reject.passkey = passKey;
    pushRaw(reject);
    return false;
  }

  // 注意：NimBLE 数值比较必须在宿主任务回调内同步应答，此处等待 BOOT 期间宿主任务
  // 无法处理其他 BLE 事件；调用方必须保证仅在配对窗口内进入，且主循环在此期间不调用 BLE API。
  const uint16_t handle = conn.getHandle();
  RawEvent prompt;
  prompt.kind = RawConfirmPrompt;
  prompt.handle = handle;
  prompt.passkey = passKey;
  pushRaw(prompt);

  const uint32_t timeoutMs = confirmTimeoutMs_.load();
  const int64_t deadline = nowMs() + static_cast<int64_t>(timeoutMs);
  bool clicked = false;
  while (nowMs() < deadline) {
    if (confirmCancel_.load()) {
      break;
    }
    if (confirmClicked_.load()) {
      clicked = true;
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(CONSOLE_PHONE_CONFIRM_POLL_MS));
  }
  if (!clicked && confirmClicked_.load()) {
    clicked = true;
  }

  confirmPending_.store(false);
  if (clicked) {
    confirmClicked_.store(false);
    RawEvent accepted;
    accepted.kind = RawConfirmAccepted;
    accepted.handle = handle;
    pushRaw(accepted);
    return true;
  }

  RawEvent reject;
  reject.kind = RawConfirmReject;
  reject.reason = confirmCancel_.load() ? RejectStopped : RejectTimeout;
  reject.handle = handle;
  reject.passkey = passKey;
  pushRaw(reject);
  return false;
}

void PhoneLink::pushRaw(const RawEvent& event)
{
  taskENTER_CRITICAL(&rawMux_);
  if (rawCount_ < CONSOLE_PHONE_RAW_QUEUE_DEPTH) {
    raw_[rawTail_] = event;
    rawTail_ = static_cast<uint8_t>((rawTail_ + 1u) % CONSOLE_PHONE_RAW_QUEUE_DEPTH);
    ++rawCount_;
  }
  taskEXIT_CRITICAL(&rawMux_);
}

bool PhoneLink::popRaw(RawEvent* out)
{
  bool has = false;
  taskENTER_CRITICAL(&rawMux_);
  if (rawCount_ > 0) {
    if (out != nullptr) {
      *out = raw_[rawHead_];
    }
    rawHead_ = static_cast<uint8_t>((rawHead_ + 1u) % CONSOLE_PHONE_RAW_QUEUE_DEPTH);
    --rawCount_;
    has = true;
  }
  taskEXIT_CRITICAL(&rawMux_);
  return has;
}

void PhoneLink::pushEvent(const PhoneEvent& event)
{
  if (evtCount_ >= CONSOLE_PHONE_EVENT_QUEUE_DEPTH) {
    ++droppedEvents_;
    return;
  }
  events_[evtTail_] = event;
  evtTail_ = static_cast<uint8_t>((evtTail_ + 1u) % CONSOLE_PHONE_EVENT_QUEUE_DEPTH);
  ++evtCount_;
}

bool PhoneLink::takeEvent(PhoneEvent* out)
{
  if (out == nullptr || evtCount_ == 0) {
    return false;
  }
  *out = events_[evtHead_];
  evtHead_ = static_cast<uint8_t>((evtHead_ + 1u) % CONSOLE_PHONE_EVENT_QUEUE_DEPTH);
  --evtCount_;
  return true;
}

void PhoneLink::emitMode(const char* mode, size_t bonds)
{
  PhoneEvent event;
  event.kind = PhoneEventKind::Mode;
  copyText(event.text, sizeof(event.text), mode);
  event.value = static_cast<uint32_t>(bonds);
  pushEvent(event);
}

void PhoneLink::emitError(const char* reason)
{
  PhoneEvent event;
  event.kind = PhoneEventKind::Error;
  copyText(event.text, sizeof(event.text), reason);
  pushEvent(event);
}

void PhoneLink::emitPairResult(bool ok, const char* reason, const char* addr, uint32_t bonds)
{
  PhoneEvent event;
  event.kind = PhoneEventKind::PairResult;
  event.ok = ok;
  copyText(event.text, sizeof(event.text), reason);
  copyText(event.addr, sizeof(event.addr), addr);
  event.value = bonds;
  pushEvent(event);
}

PhoneLink::ConnSlot* PhoneLink::findSlotByHandle(uint16_t handle)
{
  for (ConnSlot& slot : conns_) {
    if (slot.used && slot.handle == handle) {
      return &slot;
    }
  }
  return nullptr;
}

const PhoneLink::ConnSlot* PhoneLink::findSlotByHandle(uint16_t handle) const
{
  for (const ConnSlot& slot : conns_) {
    if (slot.used && slot.handle == handle) {
      return &slot;
    }
  }
  return nullptr;
}

PhoneLink::ConnSlot* PhoneLink::findFreeSlot()
{
  for (ConnSlot& slot : conns_) {
    if (!slot.used) {
      return &slot;
    }
  }
  return nullptr;
}

bool PhoneLink::hasActiveConnection() const
{
  for (const ConnSlot& slot : conns_) {
    if (slot.used && slot.connected) {
      return true;
    }
  }
  return false;
}

bool PhoneLink::isSecure(uint16_t handle) const
{
  const ConnSlot* slot = findSlotByHandle(handle);
  return slot != nullptr && slot->connected && slot->secure;
}

bool PhoneLink::isConnected(uint16_t handle) const
{
  const ConnSlot* slot = findSlotByHandle(handle);
  return slot != nullptr && slot->connected;
}

uint16_t PhoneLink::bondIdForAddr(const char* addr) const
{
  if (addr == nullptr || addr[0] == '\0') {
    return 0;
  }
  for (const BondRec& bond : bonds_) {
    if (addrEqualsString(bond.addrStr, addr)) {
      return bond.id;
    }
  }
  return 0;
}

uint16_t PhoneLink::bondIdForHandle(uint16_t handle) const
{
  const ConnSlot* slot = findSlotByHandle(handle);
  if (slot == nullptr || !slot->secure) {
    return 0;
  }
  return bondIdForAddr(slot->idAddr[0] != '\0' ? slot->idAddr : slot->otaAddr);
}

bool PhoneLink::setAppSession(uint16_t handle, bool active)
{
  ConnSlot* slot = findSlotByHandle(handle);
  if (slot == nullptr || !slot->connected || !slot->secure) {
    return false;
  }
  if (slot->appSession == active) {
    return false;
  }
  slot->appSession = active;
  PhoneEvent ev;
  ev.kind = PhoneEventKind::App;
  ev.ok = active;
  ev.hidReady = slot->subscribed;
  ev.handle = handle;
  ev.value = bondIdForAddr(slot->idAddr[0] != '\0' ? slot->idAddr : slot->otaAddr);
  copyText(ev.addr, sizeof(ev.addr), slot->idAddr[0] != '\0' ? slot->idAddr : slot->otaAddr);
  pushEvent(ev);
  return true;
}

void PhoneLink::handleConnect(const RawEvent& event, int64_t now_ms)
{
  ConnSlot* slot = findSlotByHandle(event.handle);
  if (slot == nullptr) {
    slot = findFreeSlot();
  }
  if (slot == nullptr) {
    disconnectHandle(event.handle);
    return;
  }
  *slot = ConnSlot();
  slot->used = true;
  slot->connected = true;
  slot->handle = event.handle;
  slot->connectedAtMs = now_ms;
  copyText(slot->otaAddr, sizeof(slot->otaAddr), event.addr);

  PhoneEvent out;
  out.kind = PhoneEventKind::Linked;
  out.ok = true;
  out.handle = event.handle;
  copyText(out.addr, sizeof(out.addr), event.addr);
  pushEvent(out);
}

void PhoneLink::handleDisconnect(const RawEvent& event)
{
  ConnSlot* slot = findSlotByHandle(event.handle);
  if (slot == nullptr) {
    return;
  }
  if (slot->appSession) {
    PhoneEvent app;
    app.kind = PhoneEventKind::App;
    app.ok = false;
    app.hidReady = slot->subscribed;
    app.handle = event.handle;
    app.value = bondIdForAddr(slot->idAddr[0] != '\0' ? slot->idAddr : slot->otaAddr);
    copyText(app.addr, sizeof(app.addr), slot->idAddr[0] != '\0' ? slot->idAddr : slot->otaAddr);
    pushEvent(app);
  }
  PhoneEvent out;
  out.kind = PhoneEventKind::Linked;
  out.ok = false;
  out.handle = event.handle;
  out.value = event.reason;
  copyText(out.addr, sizeof(out.addr), slot->idAddr[0] != '\0' ? slot->idAddr : slot->otaAddr);
  *slot = ConnSlot();
  pushEvent(out);
}

void PhoneLink::sampleSlot(ConnSlot& slot, int64_t now_ms)
{
  if (!slot.connected || !slot.secure) {
    return;
  }
  int8_t rssi = 0;
  if (readLiveRssi(slot.handle, &rssi)) {
    slot.rssi = rssi;
    slot.hasRssi = true;
    slot.rssiAtMs = now_ms;
  }
  if (inputReport_) {
    const bool subscribed = inputReport_.isSubscribed(slot.handle);
    if (subscribed && !slot.subscribed) {
      slot.subscribed = true;
      // 订阅建立后发送一次全 0 报告，帮助主机确认 HID 输入通道已就绪。
      const uint8_t report[1] = {0x00};
      inputReport_.setValue(report, sizeof(report));
      inputReport_.notify(slot.handle, report, sizeof(report));
      PhoneEvent ev;
      ev.kind = PhoneEventKind::Hid;
      ev.ok = true;
      ev.handle = slot.handle;
      ev.value = bondIdForAddr(slot.idAddr[0] != '\0' ? slot.idAddr : slot.otaAddr);
      copyText(ev.addr, sizeof(ev.addr), slot.idAddr[0] != '\0' ? slot.idAddr : slot.otaAddr);
      pushEvent(ev);
    } else if (!subscribed && slot.subscribed) {
      slot.subscribed = false;
      PhoneEvent ev;
      ev.kind = PhoneEventKind::Hid;
      ev.ok = false;
      ev.handle = slot.handle;
      ev.value = bondIdForAddr(slot.idAddr[0] != '\0' ? slot.idAddr : slot.otaAddr);
      copyText(ev.addr, sizeof(ev.addr), slot.idAddr[0] != '\0' ? slot.idAddr : slot.otaAddr);
      pushEvent(ev);
    }
  }
}

bool PhoneLink::readLiveRssi(uint16_t handle, int8_t* out) const
{
  if (out == nullptr) {
    return false;
  }
  int8_t rssi = 0;
  if (ble_gap_conn_rssi(handle, &rssi) != 0) {
    return false;
  }
  if (rssi == 127 || rssi > 20 || rssi < -127) {
    return false;
  }
  *out = rssi;
  return true;
}

void PhoneLink::handleAuth(const RawEvent& event, int64_t now_ms)
{
  ConnSlot* slot = findSlotByHandle(event.handle);
  if (slot == nullptr) {
    return;
  }
  const bool secured = event.status != 0 && (event.flags & 0x07u) == 0x07u;  // encrypted + bonded + authenticated
  if (secured) {
    const bool alreadySecure = slot->secure;
    const bool wasKnown = bondExists(event.addr);
    const bool pairedNow = slot->pairingConfirmed;
    slot->pairingConfirmed = false;
    slot->secure = true;
    slot->connected = true;
    copyText(slot->idAddr, sizeof(slot->idAddr), event.addr);
    refreshBonds();
    for (BondRec& bond : bonds_) {
      if (addrEqualsString(bond.addrStr, event.addr)) {
        bond.lastConnectedMs = now_ms;
      }
    }

    if (!alreadySecure) {
      PhoneEvent auth;
      auth.kind = PhoneEventKind::Auth;
      auth.ok = true;
      auth.handle = event.handle;
      auth.value = static_cast<uint32_t>(bonds_.size());
      auth.aux = bondIdForAddr(event.addr);
      copyText(auth.addr, sizeof(auth.addr), event.addr);
      pushEvent(auth);

      // 手机侧取消配对后重新配对时，NimBLE 会先删除旧绑定再重配；身份地址仍命中旧内存记录，
      // 因此以本次是否经 BOOT 确认来判定新配对，确保输出 paired 并关闭配对窗口。
      if (pairedNow || !wasKnown) {
        pairingWindow_.store(false);
        pairingDeadlineMs_ = 0;
        emitPairResult(true, "", event.addr, static_cast<uint32_t>(bonds_.size()));
      }
    }
    sampleSlot(*slot, now_ms);
    const BLEConnParams params = {CONSOLE_PHONE_CONN_MIN_INTERVAL, CONSOLE_PHONE_CONN_MAX_INTERVAL,
                                  CONSOLE_PHONE_CONN_LATENCY, CONSOLE_PHONE_CONN_TIMEOUT};
    server_.updateConnParams(event.handle, params);
    return;
  }

  const bool suppress = suppressNextAuthFailure_;
  suppressNextAuthFailure_ = false;
  const bool wasSecure = slot->secure;
  const bool pairedNow = slot->pairingConfirmed;
  slot->secure = false;
  slot->subscribed = false;
  slot->appSession = false;
  slot->pairingConfirmed = false;
  const bool windowWasOpen = pairingWindow_.load();

  // NimBLE 在部分认证失败（如旧密钥缺失）时会清理陈旧绑定；刷新内存视图，
  // 若已无任何绑定则重新开放有限时长的配对窗口，避免旧绑定状态导致无法重配。
  refreshBonds();
  if (bonds_.empty() && !pairingWindow_.load()) {
    pairingWindow_.store(true);
    pairingDeadlineMs_ = now_ms + static_cast<int64_t>(CONSOLE_PHONE_PAIR_WINDOW_DEFAULT_S) * 1000;
  }

  if (!suppress && !wasSecure) {
    PhoneEvent auth;
    auth.kind = PhoneEventKind::Auth;
    auth.ok = false;
    auth.handle = event.handle;
    auth.value = static_cast<uint32_t>(bonds_.size());
    copyText(auth.text, sizeof(auth.text), "auth_failed");
    copyText(auth.addr, sizeof(auth.addr), event.addr);
    pushEvent(auth);
    if (windowWasOpen || pairedNow) {
      emitPairResult(false, "auth_failed", event.addr, static_cast<uint32_t>(bonds_.size()));
    }
  }
  disconnectHandle(event.handle);
}

void PhoneLink::handleConfirmPrompt(const RawEvent& event)
{
  PhoneEvent out;
  out.kind = PhoneEventKind::PairPrompt;
  out.handle = event.handle;
  out.passkey = static_cast<uint16_t>(event.passkey % 1000000u);
  out.timeoutSec = static_cast<uint16_t>(confirmTimeoutMs_.load() / 1000u);
  copyText(out.text, sizeof(out.text), "waiting_numcmp");
  pushEvent(out);
}

void PhoneLink::handleConfirmAccepted(const RawEvent& event)
{
  ConnSlot* slot = findSlotByHandle(event.handle);
  if (slot != nullptr) {
    slot->pairingConfirmed = true;
  }
}

void PhoneLink::handleConfirmReject(const RawEvent& event)
{
  if (event.reason == RejectNotInWindow) {
    // 窗口外拒绝可能被任意设备高频触发，限制事件/串口输出频率
    const int64_t now = nowMs();
    if (lastNotInWindowMs_ != 0 && now - lastNotInWindowMs_ < 1000) {
      return;
    }
    lastNotInWindowMs_ = now;
    emitPairResult(false, "not_in_window", "", static_cast<uint32_t>(bonds_.size()));
    return;
  }
  if (event.reason == RejectBusy) {
    emitPairResult(false, "confirm_busy", "", static_cast<uint32_t>(bonds_.size()));
    return;
  }
  if (event.reason == RejectStoreFull) {
    suppressNextAuthFailure_ = true;
    emitPairResult(false, "bond_store_full", "", static_cast<uint32_t>(bonds_.size()));
    return;
  }
  suppressNextAuthFailure_ = true;
  pairingDeadlineMs_ = 0;
  kickUnauth_ = true;
  if (event.reason == RejectTimeout && bonds_.empty()) {
    // 未绑定任何手机时，BOOT 确认超时后重新开放有限时长的配对窗口，避免首次配对失败后失联
    pairingWindow_.store(true);
    pairingDeadlineMs_ = nowMs() + static_cast<int64_t>(CONSOLE_PHONE_PAIR_WINDOW_DEFAULT_S) * 1000;
  } else {
    pairingWindow_.store(false);
  }
  emitPairResult(false, event.reason == RejectStopped ? "boot_rejected" : "boot_timeout", "",
                 static_cast<uint32_t>(bonds_.size()));
}

void PhoneLink::drainRaw(int64_t now_ms)
{
  RawEvent event;
  while (popRaw(&event)) {
    switch (event.kind) {
      case RawConnect:
        handleConnect(event, now_ms);
        break;
      case RawDisconnect:
        handleDisconnect(event);
        break;
      case RawAuthComplete:
        handleAuth(event, now_ms);
        break;
      case RawConfirmPrompt:
        handleConfirmPrompt(event);
        break;
      case RawConfirmReject:
        handleConfirmReject(event);
        break;
      case RawConfirmAccepted:
        handleConfirmAccepted(event);
        break;
      default:
        break;
    }
  }
}

void PhoneLink::applyAdvMode(AdvMode mode)
{
  if (!adv_) {
    advMode_ = AdvMode::Off;
    return;
  }
  if (adv_.isAdvertising()) {
    adv_.stop();
  }
  advMode_ = AdvMode::Off;
  if (mode == AdvMode::Off) {
    if (reportedMode_ != AdvMode::Off) {
      reportedMode_ = AdvMode::Off;
      reportedBonds_ = bonds_.size();
      emitMode("off", bonds_.size());
    }
    return;
  }

  if (mode == AdvMode::Pairing) {
    adv_.setInterval(CONSOLE_PHONE_ADV_PAIRING_MIN_MS, CONSOLE_PHONE_ADV_PAIRING_MAX_MS);
  } else {
    adv_.setInterval(CONSOLE_PHONE_ADV_RECONNECT_MIN_MS, CONSOLE_PHONE_ADV_RECONNECT_MAX_MS);
  }
  if (!adv_.start(0)) {
    emitError("adv_start_failed");
    return;
  }
  advMode_ = mode;
  if (reportedMode_ != mode || reportedBonds_ != bonds_.size()) {
    reportedMode_ = mode;
    reportedBonds_ = bonds_.size();
    emitMode(mode == AdvMode::Pairing ? "pairing" : "reconnect", bonds_.size());
  }
}

void PhoneLink::reconcileAdvertising(int64_t now_ms)
{
  (void)now_ms;
  if (!started_ || confirmPending_.load()) {
    return;
  }
  AdvMode desired = AdvMode::Off;
  if (pairingWindow_.load()) {
    // 配对窗口优先于已在线连接：允许在保持一台手机连接时继续配对第二台手机
    desired = AdvMode::Pairing;
  } else if (hasActiveConnection()) {
    desired = AdvMode::Off;
  } else if (!bonds_.empty()) {
    desired = AdvMode::Reconnect;
  }
  if (desired != advMode_ || (desired != AdvMode::Off && !adv_.isAdvertising())) {
    applyAdvMode(desired);
  } else if (desired == AdvMode::Off && !hasActiveConnection() && reportedMode_ != AdvMode::Off) {
    reportedMode_ = AdvMode::Off;
    reportedBonds_ = bonds_.size();
    emitMode("off", bonds_.size());
  }
}

void PhoneLink::disconnectHandle(uint16_t handle)
{
  if (!server_) {
    return;
  }
  server_.disconnect(handle, 0x13);
}

void PhoneLink::scheduleDisconnect(uint16_t handle, int64_t delay_ms, int64_t now_ms)
{
  for (DeferredDisconnect& item : deferred_) {
    if (item.used && item.handle == handle) {
      item.atMs = now_ms + delay_ms;
      return;
    }
  }
  for (DeferredDisconnect& item : deferred_) {
    if (!item.used) {
      item.used = true;
      item.handle = handle;
      item.atMs = now_ms + delay_ms;
      return;
    }
  }
  disconnectHandle(handle);
}

void PhoneLink::processDeferredDisconnects(int64_t now_ms)
{
  for (DeferredDisconnect& item : deferred_) {
    if (!item.used || now_ms < item.atMs) {
      continue;
    }
    item.used = false;
    if (isConnected(item.handle)) {
      disconnectHandle(item.handle);
    }
  }
}

void PhoneLink::kickUnauthenticated(int64_t now_ms, bool force)
{
  for (ConnSlot& slot : conns_) {
    if (!slot.used || !slot.connected || slot.secure) {
      continue;
    }
    const int64_t limit = pairingWindow_.load() ? CONSOLE_PHONE_UNAUTH_PAIRING_TIMEOUT_MS
                                                : CONSOLE_PHONE_UNAUTH_TIMEOUT_MS;
    if (force || now_ms - slot.connectedAtMs >= limit) {
      disconnectHandle(slot.handle);
    }
  }
}

void PhoneLink::loadBondMap()
{
  bondMap_.clear();
  nextBondId_ = 1;
  bondMapDirty_ = false;
  if (storage_ == nullptr) {
    return;
  }
  uint8_t blob[kBondMapBlobLen] = {};
  if (!storage_->readBlob(kBondMapNvsKey, blob, sizeof(blob))) {
    return;
  }
  uint32_t magic = static_cast<uint32_t>(blob[0]) | (static_cast<uint32_t>(blob[1]) << 8) |
                   (static_cast<uint32_t>(blob[2]) << 16) | (static_cast<uint32_t>(blob[3]) << 24);
  const uint16_t version = getU16Le(blob + 4);
  if (magic != kBondMapMagic || version != kBondMapVersion) {
    return;
  }
  nextBondId_ = getU16Le(blob + 6);
  if (nextBondId_ == 0) {
    nextBondId_ = 1;
  }
  const uint8_t count = blob[8];
  if (count > kBondMapEntries) {
    return;
  }
  for (uint8_t i = 0; i < count; ++i) {
    const uint8_t* entry = blob + 9 + static_cast<size_t>(i) * 10;
    BondIdMap map;
    map.id = getU16Le(entry);
    map.type = entry[2];
    memcpy(map.addr, entry + 3, 6);
    if (map.id == 0) {
      continue;
    }
    bondMap_.push_back(map);
    if (map.id >= nextBondId_) {
      nextBondId_ = static_cast<uint16_t>(map.id + 1u);
      if (nextBondId_ == 0) {
        nextBondId_ = 1;
      }
    }
  }
}

bool PhoneLink::persistBondMap()
{
  if (storage_ == nullptr) {
    return false;
  }
  uint8_t blob[kBondMapBlobLen] = {};
  blob[0] = static_cast<uint8_t>(kBondMapMagic & 0xFFu);
  blob[1] = static_cast<uint8_t>((kBondMapMagic >> 8) & 0xFFu);
  blob[2] = static_cast<uint8_t>((kBondMapMagic >> 16) & 0xFFu);
  blob[3] = static_cast<uint8_t>((kBondMapMagic >> 24) & 0xFFu);
  putU16Le(blob + 4, kBondMapVersion);
  putU16Le(blob + 6, nextBondId_);
  const size_t count = bondMap_.size() > kBondMapEntries ? kBondMapEntries : bondMap_.size();
  blob[8] = static_cast<uint8_t>(count);
  for (size_t i = 0; i < count; ++i) {
    uint8_t* entry = blob + 9 + i * 10;
    putU16Le(entry, bondMap_[i].id);
    entry[2] = bondMap_[i].type;
    memcpy(entry + 3, bondMap_[i].addr, 6);
    entry[9] = 0;
  }
  return storage_->writeBlob(kBondMapNvsKey, blob, sizeof(blob));
}

uint16_t PhoneLink::allocateBondId(const BTAddress& addr)
{
  const uint8_t* raw = addr.data();
  const uint8_t type = static_cast<uint8_t>(addr.type());
  for (const BondIdMap& map : bondMap_) {
    if (map.type == type && memcmp(map.addr, raw, 6) == 0) {
      return map.id;
    }
  }
  if (nextBondId_ == 0) {
    nextBondId_ = 1;
  }
  const uint16_t id = nextBondId_++;
  if (nextBondId_ == 0) {
    nextBondId_ = 1;
  }
  BondIdMap map;
  map.id = id;
  map.type = static_cast<uint8_t>(addr.type());
  memcpy(map.addr, raw, 6);
  if (bondMap_.size() >= kBondMapEntries) {
    bondMap_.erase(bondMap_.begin());
  }
  bondMap_.push_back(map);
  bondMapDirty_ = true;
  return id;
}

bool PhoneLink::bondConnected(const char* addr) const
{
  for (const ConnSlot& slot : conns_) {
    if (!slot.used || !slot.connected || !slot.secure) {
      continue;
    }
    const char* idAddr = slot.idAddr[0] != '\0' ? slot.idAddr : slot.otaAddr;
    if (StrUtil::equalsIgnoreCase(idAddr, addr)) {
      return true;
    }
  }
  return false;
}

bool PhoneLink::bondHidReady(const char* addr) const
{
  for (const ConnSlot& slot : conns_) {
    if (!slot.used || !slot.connected || !slot.secure) {
      continue;
    }
    const char* idAddr = slot.idAddr[0] != '\0' ? slot.idAddr : slot.otaAddr;
    if (StrUtil::equalsIgnoreCase(idAddr, addr)) {
      return slot.subscribed;
    }
  }
  return false;
}

bool PhoneLink::bondAppSession(const char* addr) const
{
  for (const ConnSlot& slot : conns_) {
    if (!slot.used || !slot.connected || !slot.secure) {
      continue;
    }
    const char* idAddr = slot.idAddr[0] != '\0' ? slot.idAddr : slot.otaAddr;
    if (StrUtil::equalsIgnoreCase(idAddr, addr)) {
      return slot.appSession;
    }
  }
  return false;
}

void PhoneLink::refreshBonds()
{
  std::vector<BondRec> previous = bonds_;
  bonds_.clear();
  if (!security_) {
    bondCount_.store(0);
    return;
  }
  std::vector<BTAddress> list = security_.getBondedDevices();
  std::vector<BTAddress> valid;
  for (const BTAddress& addr : list) {
    if (addr && !addr.isZero()) {
      valid.push_back(addr);
    }
  }

  // 清理已不存在绑定的 bond_id 映射，保留 nextBondId_ 高水位（地址匹配含类型）
  for (size_t i = 0; bondMap_.size() > 0 && i < bondMap_.size();) {
    bool found = false;
    for (const BTAddress& addr : valid) {
      if (memcmp(addr.data(), bondMap_[i].addr, 6) == 0 &&
          static_cast<uint8_t>(addr.type()) == bondMap_[i].type) {
        found = true;
        break;
      }
    }
    if (!found) {
      bondMap_.erase(bondMap_.begin() + static_cast<long>(i));
      bondMapDirty_ = true;
    } else {
      ++i;
    }
  }

  for (const BTAddress& addr : valid) {
    BondRec rec;
    rec.addr = addr;
    formatAddr(addr, rec.addrStr);
    rec.id = allocateBondId(addr);
    for (const BondRec& old : previous) {
      if (memcmp(old.addr.data(), addr.data(), 6) == 0) {
        rec.lastConnectedMs = old.lastConnectedMs;
        break;
      }
    }
    uint8_t irk[16] = {};
    if (BLE.getPeerIRK(addr, irk)) {
      rec.hasIrk = true;
      memcpy(rec.irk, irk, sizeof(irk));
    }
    bonds_.push_back(rec);
  }
  bondCount_.store(static_cast<uint8_t>(bonds_.size()));
  if (bondMapDirty_) {
    if (persistBondMap()) {
      bondMapDirty_ = false;
    } else {
      Logger* logger = Logger::instance();
      if (logger != nullptr) {
        logger->warn("bondmap", "persist failed; keep dirty for retry");
      }
    }
  }
}

bool PhoneLink::bondExists(const char* addr) const
{
  if (addr == nullptr || addr[0] == '\0') {
    return false;
  }
  for (const BondRec& bond : bonds_) {
    if (addrEqualsString(bond.addrStr, addr)) {
      return true;
    }
  }
  return false;
}

void PhoneLink::poll()
{
  if (!started_) {
    return;
  }
  const int64_t now = nowMs();
  boot_.poll(now);
  if (boot_.takeClick()) {
    if (confirmPending_.load()) {
      confirmClicked_.store(true);
    }
  }

  drainRaw(now);

  if (pairingWindow_.load() && pairingDeadlineMs_ > 0 && now >= pairingDeadlineMs_) {
    if (confirmPending_.load()) {
      // 窗口到期同时取消挂起的数值比较确认，避免宿主任务继续等待
      confirmCancel_.store(true);
      pairingDeadlineMs_ = 0;
      pairingWindow_.store(false);
    } else {
      emitPairResult(false, "window_timeout", "", static_cast<uint32_t>(bonds_.size()));
      pairingDeadlineMs_ = 0;
      pairingWindow_.store(false);
      kickUnauth_ = true;
    }
  }

  // 确认回调运行在 NimBLE 宿主任务并同步等待 BOOT，期间主循环不调用其他 BLE API。
  if (confirmPending_.load()) {
    return;
  }

  processDeferredDisconnects(now);
  kickUnauthenticated(now, kickUnauth_);
  kickUnauth_ = false;

  if (now - lastSampleMs_ >= CONSOLE_PHONE_RSSI_INTERVAL_MS) {
    lastSampleMs_ = now;
    for (ConnSlot& slot : conns_) {
      if (slot.used && slot.connected && slot.secure) {
        sampleSlot(slot, now);
      }
    }
  }
  reconcileAdvertising(now);
}

int32_t PhoneLink::pairingRemainingSeconds(int64_t now_ms) const
{
  if (!pairingWindow_.load()) {
    return 0;
  }
  if (pairingDeadlineMs_ == 0) {
    return -1;
  }
  if (now_ms >= pairingDeadlineMs_) {
    return 0;
  }
  return static_cast<int32_t>((pairingDeadlineMs_ - now_ms + 999) / 1000);
}

size_t PhoneLink::onlineCount() const
{
  size_t count = 0;
  for (const ConnSlot& slot : conns_) {
    if (slot.used && slot.connected && slot.secure) {
      ++count;
    }
  }
  return count;
}

size_t PhoneLink::hidReadyCount() const
{
  size_t count = 0;
  for (const ConnSlot& slot : conns_) {
    if (slot.used && slot.connected && slot.secure && slot.subscribed) {
      ++count;
    }
  }
  return count;
}

size_t PhoneLink::appSessionCount() const
{
  size_t count = 0;
  for (const ConnSlot& slot : conns_) {
    if (slot.used && slot.connected && slot.secure && slot.appSession) {
      ++count;
    }
  }
  return count;
}

int PhoneLink::primaryRssi() const
{
  const ConnSlot* latest = nullptr;
  for (const ConnSlot& slot : conns_) {
    if (!slot.used || !slot.connected || !slot.secure || slot.rssiAtMs == 0) {
      continue;
    }
    if (latest == nullptr || slot.rssiAtMs > latest->rssiAtMs) {
      latest = &slot;
    }
  }
  return latest != nullptr ? static_cast<int>(latest->rssi) : 0;
}

const char* PhoneLink::phoneStateName() const
{
  if (onlineCount() > 0) {
    return "connected";
  }
  if (advMode_ != AdvMode::Off) {
    return "advertising";
  }
  return "off";
}

const char* PhoneLink::pairModeName() const
{
  if (pairingWindow_.load()) {
    return "pairing";
  }
  if (!bonds_.empty()) {
    return "reconnect";
  }
  return "off";
}

const char* PhoneLink::advModeName() const
{
  switch (advMode_) {
    case AdvMode::Pairing: return "pairing";
    case AdvMode::Reconnect: return "reconnect";
    default: return "off";
  }
}

size_t PhoneLink::copyPeers(PhonePeer* out, size_t cap) const
{
  if (out == nullptr || cap == 0) {
    return 0;
  }
  size_t count = 0;
  for (const ConnSlot& slot : conns_) {
    if (count >= cap) {
      break;
    }
    if (!slot.used || !slot.connected || !slot.secure) {
      continue;
    }
    PhonePeer& peer = out[count++];
    peer = PhonePeer();
    const char* addr = slot.idAddr[0] != '\0' ? slot.idAddr : slot.otaAddr;
    copyText(peer.addr, sizeof(peer.addr), addr);
    peer.bondId = bondIdForAddr(addr);
    peer.hasSample = slot.hasRssi && slot.rssiAtMs > 0;
    peer.rssi = slot.rssi;
    peer.sampleAtMs = slot.rssiAtMs;
    peer.connectedAtMs = slot.connectedAtMs;
    peer.hidReady = slot.subscribed;
  }
  return count;
}

size_t PhoneLink::copyBonds(PhoneBond* out, size_t cap) const
{
  if (out == nullptr || cap == 0) {
    return 0;
  }
  size_t count = 0;
  for (const BondRec& bond : bonds_) {
    if (count >= cap) {
      break;
    }
    PhoneBond& item = out[count++];
    item = PhoneBond();
    item.bondId = bond.id;
    copyText(item.addr, sizeof(item.addr), bond.addrStr);
    item.addrType = static_cast<uint8_t>(bond.addr.type());
    item.hasIrk = bond.hasIrk;
    memcpy(item.irk, bond.irk, sizeof(item.irk));
    item.connected = bondConnected(item.addr);
    item.hidReady = bondHidReady(item.addr);
    item.appSession = bondAppSession(item.addr);
    const int64_t uptime = bond.lastConnectedMs > 0 ? bond.lastConnectedMs : 0;
    item.lastConnectedMs = uptime > 0xFFFFFFFFLL ? 0xFFFFFFFFu : static_cast<uint32_t>(uptime);
  }
  return count;
}

bool PhoneLink::openPairingWindow(uint32_t seconds, const char** why)
{
  if (!started_) {
    if (why != nullptr) *why = "ble_not_started";
    return false;
  }
  if (otaBusy_.load()) {
    if (why != nullptr) *why = "ota_busy";
    return false;
  }
  if (confirmPending_.load()) {
    if (why != nullptr) *why = "confirm_busy";
    return false;
  }
  if (started_ && bondCount() >= CONSOLE_PHONE_MAX_BONDS) {
    if (why != nullptr) *why = "bond_store_full";
    return false;
  }
  pairingWindow_.store(true);
  pairingDeadlineMs_ = seconds == 0 ? 0 : nowMs() + static_cast<int64_t>(seconds) * 1000;
  reconcileAdvertising(nowMs());
  return true;
}

void PhoneLink::closePairingWindow()
{
  pairingWindow_.store(false);
  pairingDeadlineMs_ = 0;
  if (confirmPending_.load()) {
    confirmCancel_.store(true);
    return;
  }
  kickUnauth_ = true;
  kickUnauthenticated(nowMs(), true);
  kickUnauth_ = false;
  reconcileAdvertising(nowMs());
}

bool PhoneLink::deleteBond(const char* mac, const char** why)
{
  return deleteBondInternal(mac, false, why);
}

bool PhoneLink::deleteBondById(uint16_t bondId, bool deferDisconnect, const char** why)
{
  for (const BondRec& bond : bonds_) {
    if (bond.id == bondId) {
      return deleteBondInternal(bond.addrStr, deferDisconnect, why);
    }
  }
  if (why != nullptr) *why = "not_found";
  return false;
}

bool PhoneLink::deleteBondInternal(const char* mac, bool deferDisconnect, const char** why)
{
  if (!started_ || !security_) {
    if (why != nullptr) *why = "ble_not_started";
    return false;
  }
  if (otaBusy_.load()) {
    if (why != nullptr) *why = "ota_busy";
    return false;
  }
  if (confirmPending_.load()) {
    if (why != nullptr) *why = "confirm_busy";
    return false;
  }
  uint8_t bytes[6] = {};
  if (!HexUtil::parseMac(mac, bytes)) {
    if (why != nullptr) *why = "invalid_mac";
    return false;
  }
  char canonical[18];
  snprintf(canonical, sizeof(canonical), "%02X:%02X:%02X:%02X:%02X:%02X", bytes[0], bytes[1], bytes[2],
           bytes[3], bytes[4], bytes[5]);

  int found = -1;
  for (size_t i = 0; i < bonds_.size(); ++i) {
    if (StrUtil::equalsIgnoreCase(bonds_[i].addrStr, canonical)) {
      found = static_cast<int>(i);
      break;
    }
  }
  if (found < 0) {
    if (why != nullptr) *why = "not_found";
    return false;
  }
  const BTAddress target = bonds_[static_cast<size_t>(found)].addr;
  if (!security_.deleteBond(target)) {
    if (why != nullptr) *why = "delete_failed";
    return false;
  }

  const int64_t now = nowMs();
  for (ConnSlot& slot : conns_) {
    if (slot.used && slot.connected &&
        (StrUtil::equalsIgnoreCase(slot.idAddr, canonical) || StrUtil::equalsIgnoreCase(slot.otaAddr, canonical))) {
      if (deferDisconnect) {
        scheduleDisconnect(slot.handle, 250, now);
      } else {
        disconnectHandle(slot.handle);
      }
    }
  }
  refreshBonds();
  if (bonds_.empty()) {
    pairingWindow_.store(true);
    pairingDeadlineMs_ = now + static_cast<int64_t>(CONSOLE_PHONE_PAIR_WINDOW_DEFAULT_S) * 1000;
  }
  reconcileAdvertising(nowMs());
  return true;
}

bool PhoneLink::deleteAllBonds(const char** why)
{
  if (!started_ || !security_) {
    if (why != nullptr) *why = "ble_not_started";
    return false;
  }
  if (otaBusy_.load()) {
    if (why != nullptr) *why = "ota_busy";
    return false;
  }
  if (confirmPending_.load()) {
    if (why != nullptr) *why = "confirm_busy";
    return false;
  }
  if (!security_.deleteAllBonds()) {
    if (why != nullptr) *why = "delete_failed";
    return false;
  }
  for (ConnSlot& slot : conns_) {
    if (slot.used && slot.connected) {
      disconnectHandle(slot.handle);
    }
  }
  refreshBonds();
  pairingWindow_.store(true);
  pairingDeadlineMs_ = nowMs() + static_cast<int64_t>(CONSOLE_PHONE_PAIR_WINDOW_DEFAULT_S) * 1000;
  reconcileAdvertising(nowMs());
  return true;
}
