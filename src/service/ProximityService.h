#pragma once

#include <stddef.h>
#include <stdint.h>

#include <BydControl.h>

#include "app_config.h"
#include "proximity/ProximityLogic.h"

class PhoneLink;
class ControlService;
class AutoConfigRepository;
class BoundPhoneScanner;
struct AutoConfig;

enum class ProximityEventKind : uint8_t {
  Queued = 0,
  Result = 1,
  Retrying = 2,
  Aborted = 3,
  SignalLost = 4,
  Info = 5,
};

struct ProximityEvent {
  ProximityEventKind kind = ProximityEventKind::Info;
  ProximityZone zone = ProximityZone::None;
  bool ok = false;
  bool signalLoss = false;
  uint8_t retries = 0;
  int rssi = 0;
  uint8_t result = 0;
  uint8_t reason = 0;
  uint16_t delayMs = 0;
  char action[8] = {};
  char text[24] = {};
};

// 接近自动化服务：
// - 样本来源一：PhoneLink 中已认证且 HID 报告已订阅的连接，500 ms RSSI 样本；
//   仅有 APP 会话（HID 未就绪）的连接不参与聚合
// - 样本来源二：未连接绑定手机的被动扫描样本（BoundPhoneScanner，IRK/RPA 或身份地址）
// - 两个来源按 bond_id（无 bond_id 时退回地址）归并到同一对端槽位，按“取最强”聚合：
//   任一部手机靠近即靠近，全部远离或失联才算离开
// - 使用 ProximityLogic 做阈值迟滞、确认、冷却与启动远区抑制
// - auto_enabled 为自动控车总开关（默认关闭）；关闭时只跟踪状态，不触发自动解锁/锁车/失联锁车
// - 总开关开启后，按 auto_unlock / auto_lock 分别通过 ControlService 提交解锁/锁车
// - 仅 FAIL_BEFORE_TX（以及未入队的 busy/queue_full）最多重试 2 次（1 s / 2 s）
// - 配对、确认、控车占用期间暂停采样；恢复后等待 1 s 新鲜样本
class ProximityService {
public:
  ProximityService(PhoneLink& phone, ControlService& control, AutoConfigRepository& configs,
                   BoundPhoneScanner& scanner);

  void begin();
  void poll();

  // 校验并持久化配置，然后按新阈值重新初始化且不误触发当前状态
  bool applyConfig(const AutoConfig& next, const char** why);
  bool takeEvent(ProximityEvent* out);
  uint32_t droppedEvents() const { return droppedEvents_; }

  bool started() const { return started_; }
  bool paused() const { return paused_; }
  bool retryPending() const { return retry_.active; }
  bool inFlight() const { return inFlight_; }
  bool lossLockPending() const { return lossLockPending_; }
  size_t visiblePeers() const;

  // 临时驻留：由 APP 车控页通过 BLE 开启/关闭；仅 RAM 状态，重启清零。
  bool setStay(bool enabled, uint16_t minutes, int64_t now_ms, const char** why);
  bool stayActive(int64_t now_ms) const;
  uint32_t stayRemainingSec(int64_t now_ms) const;
  uint16_t stayMinutes() const { return stayMinutes_; }

  const AutoConfig& config() const;
  ProximityZone zone() const { return logic_.stable(); }
  int rssi() const { return lastRssiValid_ ? lastRssi_ : 0; }
  int cooldownSeconds(int64_t now_ms) const { return logic_.cooldownSecondsRemaining(now_ms); }
  const char* zoneName() const;
  const char* stateName() const;
  const char* detail(int64_t now_ms) const;

private:
  struct PeerSlot {
    bool used = false;
    uint16_t bondId = 0;
    char addr[18] = {};
    bool visible = false;
    bool touched = false;
    bool hidReady = false;
    int rssi = -127;
    int64_t sampleAtMs = 0;
    int64_t lastSeenMs = 0;
  };

  struct RetryState {
    bool active = false;
    ProximityZone zone = ProximityZone::None;
    bool signalLoss = false;
    uint8_t retries = 0;
    int rssi = 0;
    int64_t dueMs = 0;
  };

  ProximityConfig activeConfig() const;
  void reconfigure(int64_t now_ms);
  void enterPause(int64_t now_ms);
  void resume(int64_t now_ms);

  void updatePeers(int64_t now_ms, bool frozen);
  PeerSlot* findPeerSlot(uint16_t bondId, const char* addr);
  PeerSlot* ensurePeerSlot(uint16_t bondId, const char* addr, int64_t now_ms);
  void handleAllLost(int64_t now_ms);
  bool aggregateFresh(int64_t now_ms, int* out) const;

  void onZoneEvent(ProximityZone zone, int rssi, int64_t now_ms, bool signalLoss);
  void submitAction(ProximityZone zone, int rssi, bool signalLoss, uint8_t retries, int64_t now_ms);
  void handleFlight(int64_t now_ms);
  void scheduleRetry(ProximityZone zone, int rssi, bool signalLoss, uint8_t usedRetries, int64_t now_ms,
                     const char* why);
  bool processRetry(int64_t now_ms);
  void cancelRetry(const char* why, int64_t now_ms);
  void cancelRetryOnSignal(int rssi, int64_t now_ms);
  void fireSignalLossLock(int64_t now_ms);

  // 自动空调发送前的手机样本/停留条件门控。
  static byd_ac_gate_result_t acGateThunk(void* ctx, int64_t deadline_ms);
  byd_ac_gate_result_t checkAcGate(int64_t deadline_ms) const;
  bool hasFreshPhoneSample(int64_t now_ms) const;

  void pushEvent(const ProximityEvent& event);
  void emitAborted(ProximityZone zone, int rssi, bool signalLoss, uint8_t retries, const char* why);

  PhoneLink& phone_;
  ControlService& control_;
  AutoConfigRepository& configs_;
  BoundPhoneScanner& scanner_;

  ProximityLogic logic_;
  bool started_ = false;
  bool paused_ = false;
  int64_t pauseStartedMs_ = 0;
  int64_t graceUntilMs_ = 0;
  int64_t freshAfterMs_ = 0;

  PeerSlot peers_[PROXIMITY_MAX_PEERS] = {};
  bool hadOnline_ = false;
  bool lockArmed_ = false;
  bool lossLockPending_ = false;
  int lossRssi_ = 0;

  bool lastRssiValid_ = false;
  int lastRssi_ = 0;

  // 临时驻留（毫秒时间戳；0 表示未驻留）。
  int64_t stayUntilMs_ = 0;
  uint16_t stayMinutes_ = static_cast<uint16_t>(PROXIMITY_STAY_DEFAULT_MINUTES);

  // 自动空调门控：仅在本次自动解锁触发后、结果处理前有效。
  bool acGateArmed_ = false;
  int64_t acGateArmedAtMs_ = 0;

  RetryState retry_;
  bool inFlight_ = false;
  ProximityZone flightZone_ = ProximityZone::None;
  bool flightSignalLoss_ = false;
  int flightRssi_ = 0;
  uint8_t flightRetries_ = 0;
  uint32_t flightSeq_ = 0;

  ProximityEvent events_[PROXIMITY_EVENT_QUEUE_DEPTH] = {};
  uint8_t evtHead_ = 0;
  uint8_t evtTail_ = 0;
  uint8_t evtCount_ = 0;
  uint32_t droppedEvents_ = 0;
};
