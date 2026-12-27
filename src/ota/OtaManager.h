#pragma once

#include <stddef.h>
#include <stdint.h>

#include "ota/OtaBackend.h"

enum class OtaEventKind : uint8_t {
  Started = 0,
  Progress = 1,
  Done = 2,
  Error = 3,
  Aborted = 4,
};

struct OtaEvent {
  OtaEventKind kind = OtaEventKind::Error;
  uint32_t sessionId = 0;
  uint32_t size = 0;
  uint32_t received = 0;
  uint32_t written = 0;
  uint16_t chunkMax = 0;
  uint32_t window = 0;
  uint8_t verified = 0;
  char reason[32] = {};
};

// 蓝牙 OTA 会话状态机（不直接依赖 Arduino/BLE，便于主机端测试）：
// idle -> receiving -> finished -> (apply reboot)
// - start 校验通过后直接 Update.begin 并进入 receiving，发出 started 事件，无需 BOOT 确认
// - receiving 逐片校验 OTA_DATA（偏移连续、CRC16、长度不超声明大小），按窗口上报进度
// - finish 调用后端校验大小与 SHA-256；apply 后延时重启
// - abort/断连/错误恢复 idle，并保证未成功校验时不改变启动分区
class OtaManager {
public:
  static constexpr uint32_t kWindowBytes = 8192;
  static constexpr uint32_t kDataTimeoutMs = 10000;
  // 预留足够时间把 ota.apply 响应经 BLE 送达，避免设备先重启导致 APP 误判失败
  static constexpr uint32_t kRebootDelayMs = 1000;
  static constexpr size_t kEventQueueDepth = 12;

  enum State : uint8_t {
    Idle = 0,
    Receiving = 1,
    Finished = 2,
  };

  explicit OtaManager(OtaBackend& backend);

  // 请求开始 OTA；成功后直接开始接收并产生 Started 事件。
  // 返回 BleProtocol::Status 数值（0=OK, 1=INVALID_ARG, 4=BUSY, 7=STORAGE_ERROR）。
  uint8_t start(uint16_t handle, uint32_t size, const uint8_t sha256[32], uint16_t chunkMax, int64_t now,
                bool controlBusy, bool pairBusy, bool pairConfirm, const char** why);

  uint8_t finish(uint16_t handle, uint32_t sessionId, int64_t now, const char** why);
  uint8_t abort(uint16_t handle, uint32_t sessionId, int64_t now, const char** why);
  uint8_t apply(uint16_t handle, uint32_t sessionId, int64_t now, const char** why);

  // 主循环喂入 OTA_DATA 原始分片帧（offset u32, len u16, data, crc16）。
  void onDataFrame(uint16_t handle, const uint8_t* frame, size_t len, int64_t now);
  // 环形缓冲溢出等外部错误。
  void reportError(const char* reason, int64_t now);
  // 连接断开自动中止会话。
  void onDisconnect(uint16_t handle, int64_t now);
  // 周期调用：处理数据超时与延时重启。
  void poll(int64_t now);

  bool takeEvent(OtaEvent* out);

  State state() const { return state_; }
  const char* stateName() const;
  bool active() const { return state_ != Idle; }
  bool receiving() const { return state_ == Receiving; }
  bool finished() const { return state_ == Finished; }
  uint32_t sessionId() const { return sessionId_; }
  uint32_t size() const { return size_; }
  uint32_t received() const { return received_; }
  uint32_t written() const { return written_; }
  uint16_t chunkMax() const { return chunkMax_; }
  uint32_t window() const { return kWindowBytes; }
  uint16_t handle() const { return handle_; }

  size_t maxImageSize() { return backend_.maxImageSize(); }
  bool sha256Supported() { return backend_.sha256Supported(); }
  const char* runningPartition() { return backend_.runningPartition(); }

private:
  void reset();
  void pushEvent(const OtaEvent& event);
  void emitStateEvent(OtaEventKind kind, const char* reason);
  void failError(const char* reason);
  void abortSession(const char* reason, OtaEventKind kind);
  bool matches(uint16_t handle, uint32_t sessionId, const char** why, uint8_t* status) const;

  OtaBackend& backend_;
  State state_ = Idle;
  uint32_t sessionId_ = 0;
  uint16_t handle_ = 0;
  uint32_t size_ = 0;
  uint32_t received_ = 0;
  uint32_t written_ = 0;
  uint32_t lastProgress_ = 0;
  uint16_t chunkMax_ = 0;
  uint8_t sha256_[32] = {};
  int64_t lastDataMs_ = 0;
  int64_t rebootAtMs_ = 0;

  OtaEvent events_[kEventQueueDepth] = {};
  uint8_t evtHead_ = 0;
  uint8_t evtTail_ = 0;
  uint8_t evtCount_ = 0;
};
