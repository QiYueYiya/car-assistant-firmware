#include "AppGattService.h"

#include <string.h>

#include "app_config.h"

namespace {

constexpr const char* kInfoServiceUuid = "0000180a-0000-1000-8000-00805f9b34fb";
constexpr const char* kProtocolCharUuid = "42594449-6e66-6f2d-5072-6f746f000001";
constexpr const char* kDeviceNameCharUuid = "42594449-6e66-6f2d-5072-6f746f000002";

constexpr const char* kConsoleServiceUuid = "42594443-4f4e-534f-4c45-000000000001";
constexpr const char* kCmdCharUuid = "42594443-4f4e-534f-4c45-000000000002";
constexpr const char* kEvtCharUuid = "42594443-4f4e-534f-4c45-000000000003";

constexpr const char* kModel = "BYD-Key-Console";
constexpr const char* kHardwareRevision = "1.0";
constexpr const char* kProtocolVersion = "1";

// 未认证/未加密/未绑定连接的回调直接丢弃，防止事件订阅等待入队槽位挤占已认证命令
bool connectionSecured(const BLEConnInfo& conn)
{
  return conn.isEncrypted() && conn.isBonded() && conn.isAuthenticated();
}

}  // namespace

bool AppGattService::attach(BLEServer server, const char* deviceName)
{
  server_ = server;
  if (!server_) {
    return false;
  }

  // 设备信息服务 0x180A（只读）
  BLEService info = server_.createService(BLEUUID(kInfoServiceUuid), 15);
  if (!info) {
    return false;
  }
  struct InfoDef {
    const char* uuid;
    const char* value;
  };
  // 0x2A29 Manufacturer Name 由 HID 设备信息服务（BLEHIDDevice::manufacturer）提供，
  // 此处不可重复创建，否则同一 0x180A 服务下会出现两个相同 UUID 的特征。
  const InfoDef defs[] = {
      {"00002a24-0000-1000-8000-00805f9b34fb", kModel},
      {"00002a27-0000-1000-8000-00805f9b34fb", kHardwareRevision},
      {"00002a26-0000-1000-8000-00805f9b34fb", CONSOLE_APP_VERSION},
      {kProtocolCharUuid, kProtocolVersion},
      {kDeviceNameCharUuid, deviceName != nullptr ? deviceName : ""},
  };
  for (const InfoDef& def : defs) {
    BLECharacteristic chr = info.createCharacteristic(BLEUUID(def.uuid), BLEProperty::Read, BLEPermission::ReadOpen);
    if (!chr) {
      return false;
    }
    chr.setValue(reinterpret_cast<const uint8_t*>(def.value), strlen(def.value));
  }

  // BYD Console Service
  BLEService svc = server_.createService(BLEUUID(kConsoleServiceUuid), 10);
  if (!svc) {
    return false;
  }
  cmdChar_ = svc.createCharacteristic(BLEUUID(kCmdCharUuid), BLEProperty::Write, BLEPermission::WriteAuthenticated);
  if (!cmdChar_) {
    return false;
  }
  evtChar_ = svc.createCharacteristic(BLEUUID(kEvtCharUuid), BLEProperty::Notify, BLEPermission::None);
  if (!evtChar_) {
    return false;
  }
  cmdChar_.onWrite([this](BLECharacteristic& chr, const BLEConnInfo& conn) { onCmdWrite(chr, conn); });
  evtChar_.onSubscribe([this](BLECharacteristic& chr, const BLEConnInfo& conn, uint16_t subValue) {
    onEvtSubscribe(chr, conn, subValue);
  });
  return true;
}

void AppGattService::onCmdWrite(BLECharacteristic& chr, const BLEConnInfo& conn)
{
  if (!connectionSecured(conn)) {
    return;
  }
  size_t len = 0;
  const uint8_t* value = chr.getValue(&len);
  InputEvent event;
  event.kind = InputCmdWrite;
  event.handle = conn.getHandle();
  if (value == nullptr || len == 0 || len > sizeof(event.data)) {
    event.len = 0;
  } else {
    memcpy(event.data, value, len);
    event.len = static_cast<uint16_t>(len);
  }
  enqueueInput(event);
}

void AppGattService::onEvtSubscribe(BLECharacteristic& chr, const BLEConnInfo& conn, uint16_t subValue)
{
  (void)chr;
  if (!connectionSecured(conn)) {
    return;
  }
  InputEvent event;
  event.kind = InputEvtSubscribe;
  event.handle = conn.getHandle();
  event.subValue = static_cast<uint8_t>(subValue & 0xFFu);
  enqueueInput(event);
}

void AppGattService::enqueueInput(const InputEvent& event)
{
  // 临界区只做索引预留与发布，大结构体拷贝在临界区外完成
  uint8_t slot = 0;
  taskENTER_CRITICAL(&inputMux_);
  if (inputCount_ + inputWriting_ + inputReading_ >= kInputQueueDepth) {
    taskEXIT_CRITICAL(&inputMux_);
    droppedInputs_.fetch_add(1);
    return;
  }
  slot = inputTail_;
  inputTail_ = static_cast<uint8_t>((inputTail_ + 1u) % kInputQueueDepth);
  ++inputWriting_;
  taskEXIT_CRITICAL(&inputMux_);

  inputs_[slot] = event;

  taskENTER_CRITICAL(&inputMux_);
  ++inputCount_;
  --inputWriting_;
  taskEXIT_CRITICAL(&inputMux_);
}

bool AppGattService::takeInput(InputEvent* out)
{
  if (out == nullptr) {
    return false;
  }
  uint8_t slot = 0;
  bool has = false;
  taskENTER_CRITICAL(&inputMux_);
  if (inputCount_ > 0) {
    slot = inputHead_;
    inputHead_ = static_cast<uint8_t>((inputHead_ + 1u) % kInputQueueDepth);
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

bool AppGattService::hasPendingInput()
{
  bool has = false;
  taskENTER_CRITICAL(&inputMux_);
  has = inputCount_ > 0;
  taskEXIT_CRITICAL(&inputMux_);
  return has;
}

void AppGattService::markSubscribed(uint16_t handle, bool subscribed)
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

bool AppGattService::subscribed(uint16_t handle) const
{
  for (uint8_t i = 0; i < subCount_; ++i) {
    if (subs_[i] == handle) {
      return true;
    }
  }
  return false;
}

void AppGattService::onDisconnect(uint16_t handle)
{
  markSubscribed(handle, false);
}

void AppGattService::setWriteAuthorizer(void* ctx, bool (*allowed)(void* ctx, uint16_t handle))
{
  authCtx_ = ctx;
  authFn_ = allowed;
}

bool AppGattService::authorized(uint16_t handle) const
{
  return authFn_ == nullptr || authFn_(authCtx_, handle);
}

size_t AppGattService::maxFramePayload(uint16_t handle) const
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

bool AppGattService::writeFrame(uint16_t handle, const uint8_t* frame, size_t len)
{
  if (!evtChar_ || !subscribed(handle)) {
    return false;
  }
  return static_cast<bool>(evtChar_.notify(handle, frame, len));
}

bool AppGattService::sendResponse(uint16_t handle, uint8_t status, uint16_t seq, uint16_t opcode,
                                  const uint8_t* tlv, size_t len)
{
  if (!evtChar_ || !subscribed(handle) || !authorized(handle)) {
    return false;
  }
  struct FrameCtx {
    AppGattService* self;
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

bool AppGattService::queueEvent(uint16_t opcode, const uint8_t* tlv, size_t len, bool lowPriority)
{
  if (tlv == nullptr || len == 0 || len > kEventPayloadMax) {
    return false;
  }
  if (evtCount_ >= kEventQueueDepth) {
    // 优先丢弃最旧的低优先级事件（日志）；否则低优先级新事件直接丢弃，高优先级丢弃最旧事件。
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

void AppGattService::flushEvents(size_t maxEvents)
{
  if (!evtChar_) {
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
      // 没有成功发送（可能订阅尚未就绪），保留事件稍后重试。
      break;
    }
    evtHead_ = static_cast<uint8_t>((evtHead_ + 1u) % kEventQueueDepth);
    --evtCount_;
    ++processed;
  }
}

size_t AppGattService::activeSubscriptions() const
{
  size_t count = 0;
  for (uint8_t i = 0; i < subCount_; ++i) {
    if (authorized(subs_[i])) {
      ++count;
    }
  }
  return count;
}
