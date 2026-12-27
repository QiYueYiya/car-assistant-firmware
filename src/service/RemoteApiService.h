#pragma once

#include <stddef.h>
#include <stdint.h>

#include "app_config.h"
#include "ble/AppGattService.h"
#include "ble/BleProtocol.h"
#include "ble/OtaGattService.h"
#include "ble/PhoneLink.h"
#include "ota/OtaManager.h"
#include "service/ControlService.h"
#include "service/ProximityService.h"

class KeyRepository;
class AutoConfigRepository;
class Logger;
struct AutoConfig;

using BleProtocol::TlvReader;
using BleProtocol::TlvWriter;

// 蓝牙 APP RPC 服务（主循环任务内执行）：
// - 处理 Console CMD（0x01xx..0x06xx）与 OTA_CTRL（0x07xx）请求帧，统一 TLV 响应
// - 将控车、配对/连接、接近自动化、OTA 与日志事件编码为 EVT / OTA_CTRL 通知
// - 校验加密绑定链路；OTA 会话期间拒绝串口/APP 的控车、密钥、配置与配对变更
// - 不引入 JSON 或动态分配，所有缓冲固定大小
class RemoteApiService {
public:
  enum EventOpcode : uint16_t {
    kEventControlResult = 0x8001,
    kEventControlLockState = 0x8002,
    kEventAuto = 0x8004,
    kEventLog = 0x8005,
  };

  enum OtaEventOpcode : uint16_t {
    kOtaEventStarted = 0x8102,
    kOtaEventProgress = 0x8103,
    kOtaEventDone = 0x8104,
    kOtaEventError = 0x8105,
    kOtaEventAborted = 0x8106,
  };

  enum Opcode : uint16_t {
    kOpSystemHello = 0x0101,
    kOpSystemInfo = 0x0102,
    kOpSystemStatus = 0x0103,
    kOpSystemReboot = 0x0104,
    kOpSystemFactoryReset = 0x0105,

    kOpControlUnlock = 0x0201,
    kOpControlLock = 0x0202,
    kOpControlAc = 0x0203,
    kOpControlPowerOff = 0x0204,
    kOpControlCloseWindows = 0x0205,
    kOpControlGetResult = 0x0208,
    kOpControlOpenTrunk = 0x0209,
    kOpControlSetStay = 0x020A,

    kOpKeySetLegacy = 0x0302,
    kOpKeySetDk = 0x0303,
    kOpKeyClear = 0x0305,

    kOpBleGetStatus = 0x0401,
    kOpBlePairStart = 0x0402,
    kOpBlePairStop = 0x0403,

    kOpAutoGetConfig = 0x0501,
    kOpAutoSetConfig = 0x0502,

    kOpLogSetLevel = 0x0601,
    kOpLogStream = 0x0602,

    kOpOtaInfo = 0x0701,
    kOpOtaStart = 0x0702,
    kOpOtaFinish = 0x0703,
    kOpOtaAbort = 0x0704,
    kOpOtaApply = 0x0705,
  };

  // 能力位（system.hello/info 的 capabilities 字段）
  enum Capability : uint32_t {
    kCapControl = 1u << 0,
    kCapKey = 1u << 1,
    kCapAuto = 1u << 2,
    kCapBleManage = 1u << 3,
    kCapLog = 1u << 4,
    kCapOta = 1u << 5,
    kCapProximityScan = 1u << 6,
  };

  struct Deps {
    ControlService* control = nullptr;
    KeyRepository* keys = nullptr;
    AutoConfigRepository* autoConfigs = nullptr;
    Logger* logger = nullptr;
    PhoneLink* phone = nullptr;
    ProximityService* proximity = nullptr;
    AppGattService* appGatt = nullptr;
    OtaGattService* otaGatt = nullptr;
    OtaManager* ota = nullptr;
  };

  explicit RemoteApiService(const Deps& deps);
  RemoteApiService(const RemoteApiService&) = delete;
  RemoteApiService& operator=(const RemoteApiService&) = delete;

  // 在 PhoneLink::begin() 之后调用：注册安全校验、日志旁路
  void begin();
  // 每轮主循环调用：处理 APP 请求/OTA 控制与数据帧、推进 OTA、触发延时重启
  void poll(int64_t now_ms);

  // 事件转发（由 AppContext 在打印串口事件的同时调用）
  void onControlEvent(const ControlEvent& event);
  void onPhoneEvent(const PhoneEvent& event);
  void onProximityEvent(const ProximityEvent& event);
  void onOtaEvent(const OtaEvent& event);

  bool takeRebootDue();
  size_t droppedLogEvents() const { return droppedLogEvents_; }
  bool otaActive() const { return d_.ota != nullptr && d_.ota->active(); }
  bool otaPending() const { return pendingOta_.active; }
  bool otaLocked() const { return pendingOta_.active || otaActive(); }

private:
  // OTA 启动排队：控车尚未释放时保存请求，空闲后由主循环自动启动
  struct PendingOta {
    bool active = false;
    uint16_t handle = 0;
    uint32_t size = 0;
    uint32_t chunkMax = 0;
    uint8_t sha256[32] = {};
    int64_t createdAtMs = 0;
    int64_t deadlineMs = 0;
  };

  struct ReassemblyState {
    BleProtocol::Reassembler reasm;
    uint16_t handle = 0;
  };

  static bool authorizeThunk(void* ctx, uint16_t handle);
  static void logSinkThunk(void* ctx, int level, const char* tag, const char* message);

  bool authorize(uint16_t handle) const;
  void syncOtaBusy();
  void clearPendingOta();
  void pollPendingOta(int64_t now_ms);
  void queueOtaEventWithReason(uint16_t opcode, uint32_t sessionId, uint32_t size, const char* reason);
  void logRejected(const char* what, uint16_t handle);
  void audit(const char* action, uint16_t handle, const char* result);

  void handleLogSink(int level, const char* tag, const char* message);
  bool encodeLogEvent(uint8_t level, const char* tag, const char* message, uint32_t dropped, uint8_t* out,
                      size_t cap, size_t* outLen) const;

  // 帧处理
  void handleAppInput(const AppGattService::InputEvent& in, int64_t now);
  void handleOtaCtrlInput(const OtaGattService::CtrlEvent& in, int64_t now);
  template <typename Service>
  void processFrame(Service& svc, bool otaChannel, uint16_t handle, const uint8_t* data, size_t len, int64_t now);
  template <typename Service>
  bool sendError(Service& svc, uint16_t handle, uint8_t status, uint16_t seq, uint16_t opcode, const char* reason);
  template <typename Service>
  void finishResponse(Service& svc, uint16_t handle, uint16_t seq, uint16_t opcode, uint8_t status,
                      const char* reason, TlvWriter& writer);

  uint8_t dispatch(bool otaChannel, uint16_t handle, uint16_t seq, uint16_t opcode, const TlvReader& tlv,
                   TlvWriter& w, const char*& reason, int64_t now);

  // 各分组请求处理：返回状态码，payload 写入 w，失败原因写入 reason
  uint8_t handleSystem(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason, uint16_t handle,
                       int64_t now);
  uint8_t handleControl(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason, int64_t now);
  uint8_t handleKey(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason, uint16_t handle);
  uint8_t handleBle(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason, int64_t now,
                    uint16_t handle);
  uint8_t handleAuto(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason, int64_t now,
                     uint16_t handle);
  uint8_t handleLog(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason);
  uint8_t handleOta(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason, uint16_t handle,
                    int64_t now);

  // TLV 编码辅助
  void appendInfo(TlvWriter& w, uint16_t handle);
  void appendStatus(TlvWriter& w, uint16_t handle, int64_t now);
  void appendResult(TlvWriter& w, bool available, const BydResultInfo& r);
  void appendKeyStatus(TlvWriter& w);
  void appendBleStatus(TlvWriter& w, int64_t now);
  void appendAutoConfig(TlvWriter& w, const AutoConfig& cfg);
  void appendOtaInfo(TlvWriter& w);
  void appendAccept(TlvWriter& w, BydAccept accept);

  uint8_t mapAcceptStatus(BydAccept accept, const char*& reason) const;
  uint8_t mapPairFail(const char* why, const char*& reason) const;

  Deps d_;
  uint8_t respBuf_[BleProtocol::kMaxMessage] = {};
  ReassemblyState reasmApp_;
  ReassemblyState reasmOta_;
  // 主循环单任务复用的接收/解析暂存，避免大结构体占用主循环栈
  AppGattService::InputEvent appInputScratch_;
  OtaGattService::CtrlEvent otaCtrlScratch_;
  OtaGattService::DataFrame otaDataScratch_;
  BleProtocol::TlvReader tlvScratch_;

  PendingOta pendingOta_;
  int64_t rebootAtMs_ = 0;
  bool rebootDue_ = false;

  // 日志事件旁路
  bool logStreamEnabled_ = false;
  uint8_t logStreamLevel_ = 0;
  uint32_t lastLogEventMs_ = 0;
  uint32_t droppedLogEvents_ = 0;
  bool logThrottleActive_ = false;

  uint32_t lastRejectLogMs_ = 0;
  uint16_t lastRejectHandle_ = 0;
};
