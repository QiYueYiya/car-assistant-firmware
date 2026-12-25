#include "OtaGattService.h"

#include <string.h>

namespace {

constexpr const char* kOtaServiceUuid = "4259444f-5441-2d53-4552-564943450001";
constexpr const char* kOtaCtrlCharUuid = "4259444f-5441-2d53-4552-564943450002";
constexpr const char* kOtaDataCharUuid = "4259444f-5441-2d53-4552-564943450003";

bool connectionSecured(const BLEConnInfo& conn)
{
  return conn.isEncrypted() && conn.isBonded() && conn.isAuthenticated();
}

}  // namespace

bool OtaGattService::attach(BLEServer server)
{
  server_ = server;
  if (!server_) {
    return false;
  }
  BLEService svc = server_.createService(BLEUUID(kOtaServiceUuid), 10);
  if (!svc) {
    return false;
  }
  ctrlChar_ = svc.createCharacteristic(BLEUUID(kOtaCtrlCharUuid), BLEProperty::Write | BLEProperty::Notify,
                                       BLEPermission::WriteAuthenticated);
  if (!ctrlChar_) {
    return false;
  }
  dataChar_ = svc.createCharacteristic(BLEUUID(kOtaDataCharUuid), BLEProperty::WriteNR,
                                       BLEPermission::WriteAuthenticated);
  if (!dataChar_) {
    return false;
  }
  ctrlChar_.onWrite([this](BLECharacteristic& chr, const BLEConnInfo& conn) { onCtrlWrite(chr, conn); });
  ctrlChar_.onSubscribe([this](BLECharacteristic& chr, const BLEConnInfo& conn, uint16_t subValue) {
    onCtrlSubscribe(chr, conn, subValue);
  });
  dataChar_.onWrite([this](BLECharacteristic& chr, const BLEConnInfo& conn) { onDataWrite(chr, conn); });
  return true;
}

void OtaGattService::onCtrlWrite(BLECharacteristic& chr, const BLEConnInfo& conn)
{
  if (!connectionSecured(conn)) {
    return;
  }
  size_t len = 0;
  const uint8_t* value = chr.getValue(&len);
  CtrlEvent event;
  event.kind = InputCtrlWrite;
  event.handle = conn.getHandle();
  if (value == nullptr || len == 0 || len > sizeof(event.data)) {
    event.len = 0;
  } else {
    memcpy(event.data, value, len);
    event.len = static_cast<uint16_t>(len);
  }
  enqueueInput(event);
}

void OtaGattService::onCtrlSubscribe(BLECharacteristic& chr, const BLEConnInfo& conn, uint16_t subValue)
{
  (void)chr;
  if (!connectionSecured(conn)) {
    return;
  }
  CtrlEvent event;
  event.kind = InputCtrlSubscribe;
  event.handle = conn.getHandle();
  event.subValue = static_cast<uint8_t>(subValue & 0xFFu);
  enqueueInput(event);
}

void OtaGattService::enqueueInput(const CtrlEvent& event)
{
  uint8_t slot = 0;
  taskENTER_CRITICAL(&inputMux_);
  if (inputCount_ + inputWriting_ + inputReading_ >= kCtrlQueueDepth) {
    taskEXIT_CRITICAL(&inputMux_);
    return;
  }
  slot = inputTail_;
  inputTail_ = static_cast<uint8_t>((inputTail_ + 1u) % kCtrlQueueDepth);
  ++inputWriting_;
  taskEXIT_CRITICAL(&inputMux_);

  inputs_[slot] = event;

  taskENTER_CRITICAL(&inputMux_);
  ++inputCount_;
  --inputWriting_;
  taskEXIT_CRITICAL(&inputMux_);
}

void OtaGattService::onDataWrite(BLECharacteristic& chr, const BLEConnInfo& conn)
{
  if (!connectionSecured(conn)) {
    return;
  }
  size_t len = 0;
  const uint8_t* value = chr.getValue(&len);
  if (value == nullptr || len == 0 || len > kDataFrameMax) {
    dataOverflow_.store(true);
    return;
  }
  uint8_t slot = 0;
  taskENTER_CRITICAL(&dataMux_);
  if (dataCount_ + dataWriting_ + dataReading_ >= kDataQueueDepth) {
    taskEXIT_CRITICAL(&dataMux_);
    dataOverflow_.store(true);
    return;
  }
  slot = dataTail_;
  dataTail_ = static_cast<uint8_t>((dataTail_ + 1u) % kDataQueueDepth);
  ++dataWriting_;
  taskEXIT_CRITICAL(&dataMux_);

  DataFrame& frame = dataQueue_[slot];
  frame.handle = conn.getHandle();
  frame.len = static_cast<uint16_t>(len);
  memcpy(frame.data, value, len);

  taskENTER_CRITICAL(&dataMux_);
  ++dataCount_;
  --dataWriting_;
  taskEXIT_CRITICAL(&dataMux_);
}

bool OtaGattService::takeInput(CtrlEvent* out)
{
  if (out == nullptr) {
    return false;
  }
  uint8_t slot = 0;
  bool has = false;
  taskENTER_CRITICAL(&inputMux_);
  if (inputCount_ > 0) {
    slot = inputHead_;
    inputHead_ = static_cast<uint8_t>((inputHead_ + 1u) % kCtrlQueueDepth);
    --inputCount_;
    ++inputReading_;
    has = true;
  }
  taskEXIT_CRITICAL(&inputMux_);
  if (!has) {
    return false;
  }
  *out = inputs_[slot];
  taskENTER_CRITICAL(&inputMux_);
  --inputReading_;
  taskEXIT_CRITICAL(&inputMux_);
  return true;
}

bool OtaGattService::popData(DataFrame* out)
{
  if (out == nullptr) {
    return false;
  }
  uint8_t slot = 0;
  bool has = false;
  taskENTER_CRITICAL(&dataMux_);
  if (dataCount_ > 0) {
    slot = dataHead_;
    dataHead_ = static_cast<uint8_t>((dataHead_ + 1u) % kDataQueueDepth);
    --dataCount_;
    ++dataReading_;
    has = true;
  }
  taskEXIT_CRITICAL(&dataMux_);
  if (!has) {
    return false;
  }
  *out = dataQueue_[slot];
  taskENTER_CRITICAL(&dataMux_);
  --dataReading_;
  taskEXIT_CRITICAL(&dataMux_);
  return true;
}

bool OtaGattService::hasPendingInput()
{
  bool has = false;
  taskENTER_CRITICAL(&inputMux_);
  const bool inputPending = inputCount_ > 0;
  taskEXIT_CRITICAL(&inputMux_);
  taskENTER_CRITICAL(&dataMux_);
  has = inputPending || dataCount_ > 0;
  taskEXIT_CRITICAL(&dataMux_);
  return has;
}

bool OtaGattService::takeOverflow()
{
  return dataOverflow_.exchange(false);
}

void OtaGattService::clearData()
{
  // 等待正在临界区外写入的 BLE 回调完成发布，避免重置索引时覆盖其槽位
  for (;;) {
    taskENTER_CRITICAL(&dataMux_);
    if (dataWriting_ == 0) {
      dataHead_ = 0;
      dataTail_ = 0;
      dataCount_ = 0;
      dataReading_ = 0;
      taskEXIT_CRITICAL(&dataMux_);
      break;
    }
    taskEXIT_CRITICAL(&dataMux_);
    delay(1);
  }
  dataOverflow_.store(false);
}

void OtaGattService::markSubscribed(uint16_t handle, bool subscribed)
{
  if (handle == 0) {
    return;
  }
  for (uint8_t i = 0; i < subCount_; ++i) {
    if (subs_[i] == handle) {
      if (!subscribed) {
        subs_[i] = subs_[subCount_ - 1u];
        --subCount_;
      }
      return;
    }
  }
  if (subscribed && subCount_ < CONSOLE_PHONE_MAX_CONNECTIONS) {
    subs_[subCount_++] = handle;
  }
}

bool OtaGattService::subscribed(uint16_t handle) const
{
  for (uint8_t i = 0; i < subCount_; ++i) {
    if (subs_[i] == handle) {
      return true;
    }
  }
  return false;
}

void OtaGattService::onDisconnect(uint16_t handle)
{
  markSubscribed(handle, false);
}

void OtaGattService::setWriteAuthorizer(void* ctx, bool (*allowed)(void* ctx, uint16_t handle))
{
  authCtx_ = ctx;
  authFn_ = allowed;
}

bool OtaGattService::authorized(uint16_t handle) const
{
  return authFn_ == nullptr || authFn_(authCtx_, handle);
}

size_t OtaGattService::maxFramePayload(uint16_t handle) const
{
  if (!server_) {
    return 8;
  }
  uint16_t mtu = server_.getPeerMTU(handle);
  if (mtu < 23) {
    mtu = 23;
  }
  const int payload = static_cast<int>(mtu) - 3 - static_cast<int>(BleProtocol::kFrameOverhead);
  if (payload < 8) {
    return 8;
  }
  if (payload > static_cast<int>(BleProtocol::kMaxFramePayload)) {
    return BleProtocol::kMaxFramePayload;
  }
  return static_cast<size_t>(payload);
}

size_t OtaGattService::maxChunkData(uint16_t handle) const
{
  if (!server_) {
    return 1;
  }
  uint16_t mtu = server_.getPeerMTU(handle);
  if (mtu < 23) {
    mtu = 23;
  }
  int frameBytes = static_cast<int>(mtu) - 3;
  if (frameBytes > static_cast<int>(kDataFrameMax)) {
    frameBytes = static_cast<int>(kDataFrameMax);
  }
  const int data = frameBytes - 8;  // offset(4) + len(2) + crc(2)
  return data < 1 ? 1u : static_cast<size_t>(data);
}

bool OtaGattService::writeFrame(uint16_t handle, const uint8_t* frame, size_t len)
{
  if (!ctrlChar_ || !subscribed(handle)) {
    return false;
  }
  return static_cast<bool>(ctrlChar_.notify(handle, frame, len));
}

bool OtaGattService::sendResponse(uint16_t handle, uint8_t status, uint16_t seq, uint16_t opcode,
                                  const uint8_t* tlv, size_t len)
{
  if (!ctrlChar_ || !subscribed(handle) || !authorized(handle)) {
    return false;
  }
  struct FrameCtx {
    OtaGattService* self;
    uint16_t handle;
  } ctx{this, handle};
  const size_t maxPayload = maxFramePayload(handle);
  return BleProtocol::writeMessage(
      [](void* raw, const uint8_t* frame, size_t frameLen) {
        auto* c = static_cast<FrameCtx*>(raw);
        return c->self->writeFrame(c->handle, frame, frameLen);
      },
      &ctx, BleProtocol::kTypeResponse, status, seq, opcode, tlv, len, maxPayload);
}

bool OtaGattService::queueEvent(uint16_t opcode, const uint8_t* tlv, size_t len, bool lowPriority)
{
  if (tlv == nullptr || len == 0 || len > kEventPayloadMax) {
    return false;
  }
  if (evtCount_ >= kEventQueueDepth) {
    int victim = -1;
    for (size_t i = 0; i < evtCount_; ++i) {
      const uint8_t idx = static_cast<uint8_t>((evtHead_ + i) % kEventQueueDepth);
      if (events_[idx].lowPriority) {
        victim = static_cast<int>(idx);
        break;
      }
    }
    if (victim < 0) {
      if (lowPriority) {
        ++droppedEvents_;
        return false;
      }
      victim = evtHead_;
    }
    uint8_t idx = static_cast<uint8_t>(victim);
    for (size_t i = 0; i < evtCount_ - 1u; ++i) {
      const uint8_t next = static_cast<uint8_t>((idx + 1u) % kEventQueueDepth);
      events_[idx] = events_[next];
      idx = next;
    }
    evtTail_ = idx;
    --evtCount_;
    ++droppedEvents_;
  }
  EventMessage& msg = events_[evtTail_];
  msg = EventMessage();
  msg.lowPriority = lowPriority ? 1 : 0;
  msg.opcode = opcode;
  msg.len = static_cast<uint16_t>(len);
  memcpy(msg.data, tlv, len);
  evtTail_ = static_cast<uint8_t>((evtTail_ + 1u) % kEventQueueDepth);
  ++evtCount_;
  return true;
}

void OtaGattService::flushEvents(size_t maxEvents)
{
  if (!ctrlChar_) {
    evtCount_ = 0;
    evtHead_ = evtTail_ = 0;
    return;
  }
  if (activeSubscriptions() == 0) {
    if (evtCount_ > 0) {
      droppedEvents_ += evtCount_;
      evtHead_ = evtTail_ = 0;
      evtCount_ = 0;
    }
    return;
  }
  size_t processed = 0;
  while (evtCount_ > 0 && processed < maxEvents) {
    EventMessage& msg = events_[evtHead_];
    bool anySent = false;
    for (uint8_t i = 0; i < subCount_; ++i) {
      const uint16_t handle = subs_[i];
      if (!authorized(handle)) {
        continue;
      }
      const size_t maxPayload = maxFramePayload(handle);
      const uint16_t opcode = msg.opcode;
      const uint8_t* data = msg.data;
      const size_t dataLen = msg.len;
      size_t offset = 0;
      bool handleOk = true;
      while (offset < dataLen) {
        const size_t chunk = (dataLen - offset) > maxPayload ? maxPayload : (dataLen - offset);
        const uint8_t flags = static_cast<uint8_t>((offset == 0 ? BleProtocol::kFlagFirst : 0) |
                                                  (offset + chunk == dataLen ? BleProtocol::kFlagLast : 0));
        const size_t n = BleProtocol::encodeFrame(frameBuf_, sizeof(frameBuf_), BleProtocol::kTypeEvent, flags, 0, 0,
                                                  opcode, data + offset, chunk);
        if (n == 0 || !writeFrame(handle, frameBuf_, n)) {
          handleOk = false;
          break;
        }
        offset += chunk;
      }
      if (handleOk) {
        anySent = true;
      }
    }
    if (!anySent) {
      // 通知尚未就绪时保留事件，下一轮重试；队列满时由 queueEvent 丢弃最旧低优先级事件。
      break;
    }
    evtHead_ = static_cast<uint8_t>((evtHead_ + 1u) % kEventQueueDepth);
    --evtCount_;
    ++processed;
  }
}

size_t OtaGattService::activeSubscriptions() const
{
  size_t count = 0;
  for (uint8_t i = 0; i < subCount_; ++i) {
    if (authorized(subs_[i])) {
      ++count;
    }
  }
  return count;
}
