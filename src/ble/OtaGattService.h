#pragma once

#include <stddef.h>
#include <stdint.h>

#include <atomic>

#include <Arduino.h>
#include <BLE.h>

#include "app_config.h"
#include "ble/BleProtocol.h"
#include "console_config.h"

// BYD OTA GATT 服务：
// - OTA_CTRL：写请求帧 + 通知响应/OTA 事件（统一帧格式）
// - OTA_DATA：纯二进制分片帧，回调仅入队，由主循环校验并写入
class OtaGattService {
public:
  static constexpr size_t kCtrlQueueDepth = 5;
  // 每项约 516 字节；16 深度约 8.3 KB，配合每轮主循环写入预算可覆盖 Flash 擦写抖动
  static constexpr size_t kDataQueueDepth = 16;
  static constexpr size_t kDataFrameMax = 512;
  static constexpr size_t kEventQueueDepth = 12;
  static constexpr size_t kEventPayloadMax = 320;

  enum InputKind : uint8_t {
    InputCtrlWrite = 0,
    InputCtrlSubscribe = 1,
  };

  struct CtrlEvent {
    uint8_t kind = InputCtrlWrite;
    uint8_t subValue = 0;
    uint16_t handle = 0;
    uint16_t len = 0;
    // 一帧最大为 10 字节头 + 500 字节负载 + 2 字节 CRC，需容纳完整帧
    uint8_t data[BleProtocol::kFrameOverhead + BleProtocol::kMaxFramePayload] = {};
  };

  struct DataFrame {
    uint16_t handle = 0;
    uint16_t len = 0;
    uint8_t data[kDataFrameMax] = {};
  };

  struct EventMessage {
    uint8_t lowPriority = 0;
    uint16_t opcode = 0;
    uint16_t len = 0;
    uint8_t data[kEventPayloadMax] = {};
  };

  OtaGattService() = default;
  OtaGattService(const OtaGattService&) = delete;
  OtaGattService& operator=(const OtaGattService&) = delete;

  bool attach(BLEServer server);

  bool takeInput(CtrlEvent* out);
  bool popData(DataFrame* out);
  bool hasPendingInput();
  bool takeOverflow();
  void clearData();

  void markSubscribed(uint16_t handle, bool subscribed);
  bool subscribed(uint16_t handle) const;
  void onDisconnect(uint16_t handle);

  void setWriteAuthorizer(void* ctx, bool (*allowed)(void* ctx, uint16_t handle));
  bool authorized(uint16_t handle) const;

  size_t maxFramePayload(uint16_t handle) const;
  size_t maxChunkData(uint16_t handle) const;
  bool sendResponse(uint16_t handle, uint8_t status, uint16_t seq, uint16_t opcode, const uint8_t* tlv, size_t len);
  bool queueEvent(uint16_t opcode, const uint8_t* tlv, size_t len, bool lowPriority);
  void flushEvents(size_t maxEvents = 1);

  size_t droppedEvents() const { return droppedEvents_; }
  size_t activeSubscriptions() const;

private:
  void onCtrlWrite(BLECharacteristic& chr, const BLEConnInfo& conn);
  void onCtrlSubscribe(BLECharacteristic& chr, const BLEConnInfo& conn, uint16_t subValue);
  void onDataWrite(BLECharacteristic& chr, const BLEConnInfo& conn);
  void enqueueInput(const CtrlEvent& event);
  bool writeFrame(uint16_t handle, const uint8_t* frame, size_t len);

  BLEServer server_;
  BLECharacteristic ctrlChar_;
  BLECharacteristic dataChar_;

  CtrlEvent inputs_[kCtrlQueueDepth] = {};
  uint8_t inputHead_ = 0;
  uint8_t inputTail_ = 0;
  uint8_t inputCount_ = 0;
  uint8_t inputWriting_ = 0;
  uint8_t inputReading_ = 0;
  portMUX_TYPE inputMux_ = portMUX_INITIALIZER_UNLOCKED;

  DataFrame dataQueue_[kDataQueueDepth] = {};
  uint8_t dataHead_ = 0;
  uint8_t dataTail_ = 0;
  uint8_t dataCount_ = 0;
  uint8_t dataWriting_ = 0;
  uint8_t dataReading_ = 0;
  portMUX_TYPE dataMux_ = portMUX_INITIALIZER_UNLOCKED;
  std::atomic<bool> dataOverflow_{false};
  uint8_t frameBuf_[BleProtocol::kFrameOverhead + BleProtocol::kMaxFramePayload] = {};

  EventMessage events_[kEventQueueDepth] = {};
  uint8_t evtHead_ = 0;
  uint8_t evtTail_ = 0;
  uint8_t evtCount_ = 0;
  size_t droppedEvents_ = 0;

  uint16_t subs_[CONSOLE_PHONE_MAX_CONNECTIONS] = {};
  uint8_t subCount_ = 0;

  void* authCtx_ = nullptr;
  bool (*authFn_)(void* ctx, uint16_t handle) = nullptr;
};
