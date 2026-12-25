#pragma once

#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <memory>
#include <vector>

#include <Arduino.h>
#include <BLE.h>

#include "app_config.h"
#include "ble/BootButton.h"

class NvsStore;
class AppGattService;
class OtaGattService;

// 已认证手机连接快照（供接近自动化读取）
struct PhonePeer {
  char addr[18] = {};
  uint16_t bondId = 0;
  bool hasSample = false;
  int8_t rssi = 0;
  int64_t sampleAtMs = 0;
  int64_t connectedAtMs = 0;
  bool hidReady = false;
};

struct PhoneBond {
  uint16_t bondId = 0;
  char addr[18] = {};
  uint8_t addrType = 0;  // BTAddress::Type（0=public, 1=random, 2=public_id, 3=random_id）
  bool hasIrk = false;
  uint8_t irk[16] = {};  // 仅固件内部用于 RPA 扫描匹配，不下发 APP
  bool connected = false;
  bool hidReady = false;
  bool appSession = false;
  uint32_t lastConnectedMs = 0;  // 单调运行时间（ms），0 表示本次启动尚未连接
  char name[24] = {};
};

enum class PhoneEventKind : uint8_t {
  Mode = 0,
  PairPrompt = 1,
  PairResult = 2,
  Linked = 3,
  Auth = 4,
  Hid = 5,
  Error = 6,
  App = 7,
};

struct PhoneEvent {
  PhoneEventKind kind = PhoneEventKind::Error;
  bool ok = false;
  bool hidReady = false;
  uint16_t handle = 0;
  uint16_t passkey = 0;
  uint16_t timeoutSec = 0;
  uint32_t value = 0;
  uint32_t aux = 0;
  char addr[18] = {};
  char text[24] = {};
};

// 手机侧 BLE HID 外设与配对/回连管理：
// - 唯一持有 BLE.begin() 的初始化入口，BydControl 复用同一协议栈
// - 无绑定启动时持续开启配对广播；有绑定时仅广播等待系统自动回连
// - 配对使用 LE Secure Connections + Numeric Comparison + MITM + Bonding，
//   BOOT 单击确认；绑定由 NimBLE NVS 持久化
// - 注册 APP 自定义 GATT 服务（Console / OTA），同一手机复用 HID 连接
// - 维护固件分配的稳定 bond_id（NVS 持久化）以及 HID/APP 会话隔离
// - 回调只写事件队列，BLE API 均在主循环任务调用
class PhoneLink {
public:
  PhoneLink();
  ~PhoneLink();

  PhoneLink(const PhoneLink&) = delete;
  PhoneLink& operator=(const PhoneLink&) = delete;

  // 以下依赖必须在 begin() 之前设置
  void attachStorage(NvsStore* nvs) { storage_ = nvs; }
  void setAppServices(AppGattService* app, OtaGattService* ota)
  {
    appGatt_ = app;
    otaGatt_ = ota;
  }

  void begin();
  void poll();

  bool started() const { return started_; }
  bool pairingWindowActive() const { return pairingWindow_.load(); }
  bool confirmationPending() const { return confirmPending_.load(); }
  bool pairWindowIndefinite() const { return pairingWindow_.load() && pairingDeadlineMs_ == 0; }
  int32_t pairingRemainingSeconds(int64_t now_ms) const;

  size_t bondCount() const { return bondCount_.load(); }
  size_t onlineCount() const;
  size_t hidReadyCount() const;
  size_t appSessionCount() const;
  int primaryRssi() const;
  const char* phoneStateName() const;
  const char* pairModeName() const;
  const char* advModeName() const;
  const char* deviceName() const { return name_; }

  bool isSecure(uint16_t handle) const;
  bool isConnected(uint16_t handle) const;
  uint16_t bondIdForHandle(uint16_t handle) const;
  uint16_t bondIdForAddr(const char* addr) const;
  // 标记 APP 会话（EVT 订阅/CMD 访问/OTA 访问）；返回是否发生变化
  bool setAppSession(uint16_t handle, bool active);

  // OTA 会话占用标志：阻止配对窗口与配对确认，避免 BOOT 点击竞争
  void setOtaBusy(bool busy) { otaBusy_.store(busy); }
  bool otaBusy() const { return otaBusy_.load(); }

  size_t copyPeers(PhonePeer* out, size_t cap) const;
  size_t copyBonds(PhoneBond* out, size_t cap) const;
  bool takeEvent(PhoneEvent* out);
  uint32_t droppedEvents() const { return droppedEvents_; }
  bool hasPendingWork() const { return rawCount_ > 0 || evtCount_ > 0 || confirmPending_.load(); }

  // 控制台/APP 操作（主循环任务）
  bool openPairingWindow(uint32_t seconds, const char** why);
  void closePairingWindow();
  bool deleteBond(const char* mac, const char** why);
  bool deleteBondById(uint16_t bondId, bool deferDisconnect, const char** why);
  bool deleteAllBonds(const char** why);

private:
  enum class AdvMode : uint8_t {
    Off = 0,
    Pairing = 1,
    Reconnect = 2,
  };

  enum RawKind : uint8_t {
    RawConnect = 0,
    RawDisconnect,
    RawAuthComplete,
    RawConfirmPrompt,
    RawConfirmReject,
    RawConfirmAccepted,
  };

  enum ConfirmRejectReason : uint8_t {
    RejectTimeout = 1,
    RejectStopped = 2,
    RejectNotInWindow = 3,
    RejectBusy = 4,
    RejectStoreFull = 5,
  };

  struct RawEvent {
    uint8_t kind = 0;
    uint8_t status = 0;
    uint8_t flags = 0;
    uint8_t reason = 0;
    uint16_t handle = 0;
    uint32_t passkey = 0;
    char addr[18] = {};
  };

  struct ConnSlot {
    bool used = false;
    bool connected = false;
    bool secure = false;
    bool subscribed = false;
    bool pairingConfirmed = false;
    bool appSession = false;
    uint16_t handle = 0;
    int8_t rssi = 0;
    bool hasRssi = false;
    int64_t rssiAtMs = 0;
    int64_t connectedAtMs = 0;
    char otaAddr[18] = {};
    char idAddr[18] = {};
  };

  struct BondRec {
    BTAddress addr;
    char addrStr[18] = {};
    uint16_t id = 0;
    bool hasIrk = false;
    uint8_t irk[16] = {};
    int64_t lastConnectedMs = 0;
  };

  struct BondIdMap {
    uint16_t id = 0;
    uint8_t type = 0;
    uint8_t addr[6] = {};
  };

  struct DeferredDisconnect {
    bool used = false;
    uint16_t handle = 0;
    int64_t atMs = 0;
  };

  void buildDeviceName();
  bool beginBle();
  bool buildHid();
  void setupSecurity();
  void setupServerCallbacks();
  void pushRaw(const RawEvent& event);
  bool popRaw(RawEvent* out);
  void drainRaw(int64_t now_ms);
  void pushEvent(const PhoneEvent& event);
  void emitMode(const char* mode, size_t bonds);
  void emitError(const char* reason);
  void emitPairResult(bool ok, const char* reason, const char* addr, uint32_t bonds);

  void handleConnect(const RawEvent& event, int64_t now_ms);
  void handleDisconnect(const RawEvent& event);
  void handleAuth(const RawEvent& event, int64_t now_ms);
  void handleConfirmPrompt(const RawEvent& event);
  void handleConfirmReject(const RawEvent& event);
  void handleConfirmAccepted(const RawEvent& event);

  // BLE 回调（NimBLE 宿主任务）：仅写无锁队列/原子标志，不打印、不阻塞（确认回调除外）
  bool onConfirmPassKey(const BLEConnInfo& conn, uint32_t passKey);
  void onAuthComplete(const BLEConnInfo& conn, bool success);
  void onServerConnect(const BLEConnInfo& conn);
  void onServerDisconnect(const BLEConnInfo& conn, uint8_t reason);

  ConnSlot* findSlotByHandle(uint16_t handle);
  const ConnSlot* findSlotByHandle(uint16_t handle) const;
  ConnSlot* findFreeSlot();
  void sampleSlot(ConnSlot& slot, int64_t now_ms);
  bool readLiveRssi(uint16_t handle, int8_t* out) const;

  void refreshBonds();
  bool bondExists(const char* addr) const;
  bool deleteBondInternal(const char* mac, bool deferDisconnect, const char** why);
  void scheduleDisconnect(uint16_t handle, int64_t delay_ms, int64_t now_ms);
  void processDeferredDisconnects(int64_t now_ms);
  void disconnectHandle(uint16_t handle);
  void kickUnauthenticated(int64_t now_ms, bool force);
  void reconcileAdvertising(int64_t now_ms);
  void applyAdvMode(AdvMode mode);
  bool hasActiveConnection() const;

  void loadBondMap();
  bool persistBondMap();
  uint16_t allocateBondId(const BTAddress& addr);
  bool bondConnected(const char* addr) const;
  bool bondHidReady(const char* addr) const;
  bool bondAppSession(const char* addr) const;

  BootButton boot_;

  bool started_ = false;
  bool bleOwned_ = false;
  bool serverStarted_ = false;
  char name_[CONSOLE_PHONE_NAME_LEN] = {};

  BLEServer server_;
  BLESecurity security_;
  BLEAdvertising adv_;
  std::unique_ptr<BLEHIDDevice> hid_;
  BLECharacteristic inputReport_;

  NvsStore* storage_ = nullptr;
  AppGattService* appGatt_ = nullptr;
  OtaGattService* otaGatt_ = nullptr;

  AdvMode advMode_ = AdvMode::Off;
  AdvMode reportedMode_ = AdvMode::Off;
  size_t reportedBonds_ = 0;
  int64_t lastSampleMs_ = 0;
  bool kickUnauth_ = false;
  bool suppressNextAuthFailure_ = false;
  int64_t lastNotInWindowMs_ = 0;

  std::atomic<bool> pairingWindow_{false};
  int64_t pairingDeadlineMs_ = 0;  // 0 = 无限等待

  std::atomic<bool> confirmPending_{false};
  std::atomic<bool> confirmClicked_{false};
  std::atomic<bool> confirmCancel_{false};
  std::atomic<uint32_t> confirmTimeoutMs_{CONSOLE_PHONE_CONFIRM_TIMEOUT_MS};
  std::atomic<bool> otaBusy_{false};

  RawEvent raw_[CONSOLE_PHONE_RAW_QUEUE_DEPTH] = {};
  uint8_t rawHead_ = 0;
  uint8_t rawTail_ = 0;
  uint8_t rawCount_ = 0;
  portMUX_TYPE rawMux_ = portMUX_INITIALIZER_UNLOCKED;

  PhoneEvent events_[CONSOLE_PHONE_EVENT_QUEUE_DEPTH] = {};
  uint8_t evtHead_ = 0;
  uint8_t evtTail_ = 0;
  uint8_t evtCount_ = 0;
  uint32_t droppedEvents_ = 0;

  ConnSlot conns_[CONSOLE_PHONE_MAX_CONNECTIONS] = {};
  std::vector<BondRec> bonds_;
  std::vector<BondIdMap> bondMap_;
  uint16_t nextBondId_ = 1;
  bool bondMapDirty_ = false;
  std::atomic<uint8_t> bondCount_{0};

  DeferredDisconnect deferred_[CONSOLE_PHONE_MAX_CONNECTIONS] = {};
};
