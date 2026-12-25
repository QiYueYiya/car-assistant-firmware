#pragma once

#include <stddef.h>
#include <stdint.h>

#include <atomic>

#include <Arduino.h>
#include <BLE.h>

#include "app_config.h"
#include "ble/BleProtocol.h"
#include "console_config.h"

// BLE Console GATT 服务：CMD（写请求帧）、EVT（通知响应/事件）以及设备信息服务。
// BLE 回调只把数据拷贝进固定队列；帧处理、响应发送和事件发送均在主循环执行。
class AppGattService {
public:
  static constexpr size_t kInputQueueDepth = 6;
  static constexpr size_t kEventQueueDepth = 10;
  static constexpr size_t kEventPayloadMax = 320;

  enum InputKind : uint8_t {
    InputCmdWrite = 0,
    InputEvtSubscribe = 1,
  };

  struct InputEvent {
    uint8_t kind = InputCmdWrite;
    uint8_t subValue = 0;
    uint16_t handle = 0;
    uint16_t len = 0;
    // 一帧最大为 10 字节头 + 500 字节负载 + 2 字节 CRC，需容纳完整帧
    uint8_t data[BleProtocol::kFrameOverhead + BleProtocol::kMaxFramePayload] = {};
  };

  struct EventMessage {
    uint8_t lowPriority = 0;
    uint16_t opcode = 0;
    uint16_t len = 0;
    uint8_t data[kEventPayloadMax] = {};
  };

  AppGattService() = default;
  AppGattService(const AppGattService&) = delete;
  AppGattService& operator=(const AppGattService&) = delete;

  // 必须在 BLEServer::start() 之前调用。
  bool attach(BLEServer server, const char* deviceName);

  bool takeInput(InputEvent* out);
  bool hasPendingInput();
  void markSubscribed(uint16_t handle, bool subscribed);
  bool subscribed(uint16_t handle) const;
  void onDisconnect(uint16_t handle);

  // 设置响应/事件发送前的安全校验（主循环调用），仅对已认证绑定连接发送。
  void setWriteAuthorizer(void* ctx, bool (*allowed)(void* ctx, uint16_t handle));
  bool authorized(uint16_t handle) const;

  size_t maxFramePayload(uint16_t handle) const;
  bool sendResponse(uint16_t handle, uint8_t status, uint16_t seq, uint16_t opcode, const uint8_t* tlv, size_t len);
  bool queueEvent(uint16_t opcode, const uint8_t* tlv, size_t len, bool lowPriority);
  void flushEvents(size_t maxEvents = 1);

  size_t droppedEvents() const { return droppedEvents_; }
  size_t droppedInputs() const { return droppedInputs_; }
  size_t activeSubscriptions() const;

private:
  void onCmdWrite(BLECharacteristic& chr, const BLEConnInfo& conn);
  void onEvtSubscribe(BLECharacteristic& chr, const BLEConnInfo& conn, uint16_t subValue);
  void enqueueInput(const InputEvent& event);
  bool writeFrame(uint16_t handle, const uint8_t* frame, size_t len);

  BLEServer server_;
  BLECharacteristic cmdChar_;
  BLECharacteristic evtChar_;

  InputEvent inputs_[kInputQueueDepth] = {};
  uint8_t inputHead_ = 0;
  uint8_t inputTail_ = 0;
  uint8_t inputCount_ = 0;
  uint8_t inputWriting_ = 0;
  uint8_t inputReading_ = 0;
  portMUX_TYPE inputMux_ = portMUX_INITIALIZER_UNLOCKED;
  std::atomic<uint32_t> droppedInputs_{0};
  uint8_t frameBuf_[BleProtocol::kFrameOverhead + BleProtocol::kMaxFramePayload] = {};

  EventMessage events_[kEventQueueDepth] = {};
  uint8_t evtHead_ = 0;
  uint8_t evtTail_ = 0;
  uint8_t evtCount_ = 0;
  size_t droppedEvents_ = 0;
  bool highDropPending_ = false;
  uint16_t highDropOpcode_ = 0;

  uint16_t subs_[CONSOLE_PHONE_MAX_CONNECTIONS] = {};
  uint8_t subCount_ = 0;

  void* authCtx_ = nullptr;
  bool (*authFn_)(void* ctx, uint16_t handle) = nullptr;
};
