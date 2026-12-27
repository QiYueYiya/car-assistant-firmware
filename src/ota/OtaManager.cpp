#include "OtaManager.h"

#include <string.h>

#include "ble/BleProtocol.h"

namespace {

void copyReason(char* dst, size_t cap, const char* src)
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

void shaToHex(const uint8_t sha[32], char out[65])
{
  static const char* kHex = "0123456789abcdef";
  for (size_t i = 0; i < 32; ++i) {
    out[i * 2] = kHex[(sha[i] >> 4) & 0x0Fu];
    out[i * 2 + 1] = kHex[sha[i] & 0x0Fu];
  }
  out[64] = '\0';
}

uint16_t readU16Le(const uint8_t* in)
{
  return static_cast<uint16_t>(in[0]) | static_cast<uint16_t>(static_cast<uint16_t>(in[1]) << 8);
}

uint32_t readU32Le(const uint8_t* in)
{
  return static_cast<uint32_t>(in[0]) | (static_cast<uint32_t>(in[1]) << 8) |
         (static_cast<uint32_t>(in[2]) << 16) | (static_cast<uint32_t>(in[3]) << 24);
}

}  // namespace

OtaManager::OtaManager(OtaBackend& backend) : backend_(backend) {}

const char* OtaManager::stateName() const
{
  switch (state_) {
    case Receiving: return "receiving";
    case Finished: return "finished";
    default: return "idle";
  }
}

void OtaManager::reset()
{
  state_ = Idle;
  handle_ = 0;
  size_ = 0;
  received_ = 0;
  written_ = 0;
  lastProgress_ = 0;
  chunkMax_ = 0;
  memset(sha256_, 0, sizeof(sha256_));
  lastDataMs_ = 0;
  rebootAtMs_ = 0;
}

void OtaManager::pushEvent(const OtaEvent& event)
{
  if (evtCount_ >= kEventQueueDepth) {
    // 丢弃最旧事件，保留最新状态
    evtHead_ = static_cast<uint8_t>((evtHead_ + 1u) % kEventQueueDepth);
    --evtCount_;
  }
  events_[evtTail_] = event;
  evtTail_ = static_cast<uint8_t>((evtTail_ + 1u) % kEventQueueDepth);
  ++evtCount_;
}

void OtaManager::emitStateEvent(OtaEventKind kind, const char* reason)
{
  OtaEvent ev;
  ev.kind = kind;
  ev.sessionId = sessionId_;
  ev.size = size_;
  ev.received = received_;
  ev.written = written_;
  ev.chunkMax = chunkMax_;
  ev.window = kWindowBytes;
  if (kind == OtaEventKind::Done) {
    ev.verified = 1;
  }
  copyReason(ev.reason, sizeof(ev.reason), reason);
  pushEvent(ev);
}

void OtaManager::abortSession(const char* reason, OtaEventKind kind)
{
  if (state_ == Receiving) {
    backend_.abort();
  } else if (state_ == Finished) {
    backend_.restoreBootPartition();
  }
  const uint32_t sid = sessionId_;
  const uint32_t size = size_;
  reset();
  OtaEvent ev;
  ev.kind = kind;
  ev.sessionId = sid;
  ev.size = size;
  copyReason(ev.reason, sizeof(ev.reason), reason);
  pushEvent(ev);
}

void OtaManager::failError(const char* reason)
{
  abortSession(reason, OtaEventKind::Error);
}

uint8_t OtaManager::start(uint16_t handle, uint32_t size, const uint8_t sha256[32], uint16_t chunkMax, int64_t now,
                          bool controlBusy, bool pairBusy, bool pairConfirm, const char** why)
{
  if (why != nullptr) *why = nullptr;
  if (state_ != Idle) {
    if (why != nullptr) *why = "ota_busy";
    return BleProtocol::kBusy;
  }
  if (controlBusy) {
    if (why != nullptr) *why = "control_busy";
    return BleProtocol::kBusy;
  }
  if (pairBusy || pairConfirm) {
    if (why != nullptr) *why = pairConfirm ? "confirm_busy" : "pair_busy";
    return BleProtocol::kBusy;
  }
  if (sha256 == nullptr) {
    if (why != nullptr) *why = "missing_sha256";
    return BleProtocol::kInvalidArg;
  }
  bool allZero = true;
  for (size_t i = 0; i < 32; ++i) {
    if (sha256[i] != 0) {
      allZero = false;
      break;
    }
  }
  if (allZero) {
    if (why != nullptr) *why = "invalid_sha256";
    return BleProtocol::kInvalidArg;
  }
  const size_t maxSize = backend_.maxImageSize();
  if (size == 0 || maxSize == 0 || size > maxSize) {
    if (why != nullptr) *why = "size_out_of_range";
    return BleProtocol::kInvalidArg;
  }
  if (chunkMax == 0) {
    if (why != nullptr) *why = "invalid_chunk_max";
    return BleProtocol::kInvalidArg;
  }

  ++sessionId_;
  if (sessionId_ == 0) {
    sessionId_ = 1;
  }
  handle_ = handle;
  size_ = size;
  received_ = 0;
  written_ = 0;
  lastProgress_ = 0;
  chunkMax_ = chunkMax;
  memcpy(sha256_, sha256, 32);
  lastDataMs_ = now;
  rebootAtMs_ = 0;

  char hex[65];
  shaToHex(sha256_, hex);
  if (!backend_.begin(size_, hex)) {
    const uint32_t sid = sessionId_;
    reset();
    OtaEvent ev;
    ev.kind = OtaEventKind::Error;
    ev.sessionId = sid;
    ev.size = size;
    copyReason(ev.reason, sizeof(ev.reason), "flash_begin_failed");
    pushEvent(ev);
    if (why != nullptr) *why = "flash_begin_failed";
    return BleProtocol::kStorageError;
  }
  state_ = Receiving;
  emitStateEvent(OtaEventKind::Started, "");
  return BleProtocol::kOk;
}

bool OtaManager::matches(uint16_t handle, uint32_t sessionId, const char** why, uint8_t* status) const
{
  if (state_ == Idle) {
    if (status != nullptr) *status = BleProtocol::kNotReady;
    if (why != nullptr) *why = "no_active_session";
    return false;
  }
  if (handle_ != handle) {
    if (status != nullptr) *status = BleProtocol::kUnauthorized;
    if (why != nullptr) *why = "wrong_connection";
    return false;
  }
  if (sessionId != 0 && sessionId_ != sessionId) {
    if (status != nullptr) *status = BleProtocol::kInvalidArg;
    if (why != nullptr) *why = "session_mismatch";
    return false;
  }
  return true;
}

uint8_t OtaManager::finish(uint16_t handle, uint32_t sessionId, int64_t now, const char** why)
{
  (void)now;
  uint8_t status = BleProtocol::kOk;
  if (why != nullptr) *why = nullptr;
  if (state_ == Finished) {
    if (handle_ == handle && (sessionId == 0 || sessionId == sessionId_)) {
      return BleProtocol::kOk;
    }
  }
  if (!matches(handle, sessionId, why, &status)) {
    return status;
  }
  if (state_ != Receiving) {
    if (why != nullptr) *why = "not_receiving";
    return BleProtocol::kNotReady;
  }
  if (received_ != size_) {
    failError("size_mismatch");
    if (why != nullptr) *why = "size_mismatch";
    return BleProtocol::kInvalidArg;
  }
  if (!backend_.end(true)) {
    failError("verify_failed");
    if (why != nullptr) *why = "verify_failed";
    return BleProtocol::kStorageError;
  }
  state_ = Finished;
  emitStateEvent(OtaEventKind::Done, "verified");
  return BleProtocol::kOk;
}

uint8_t OtaManager::apply(uint16_t handle, uint32_t sessionId, int64_t now, const char** why)
{
  if (why != nullptr) *why = nullptr;
  uint8_t status = BleProtocol::kOk;
  if (state_ != Finished) {
    if (why != nullptr) *why = "not_finished";
    return BleProtocol::kNotReady;
  }
  if (!matches(handle, sessionId, why, &status)) {
    return status;
  }
  rebootAtMs_ = now + static_cast<int64_t>(kRebootDelayMs);
  return BleProtocol::kOk;
}

uint8_t OtaManager::abort(uint16_t handle, uint32_t sessionId, int64_t now, const char** why)
{
  (void)now;
  if (why != nullptr) *why = nullptr;
  if (state_ == Idle) {
    return BleProtocol::kOk;
  }
  if (state_ == Finished && rebootAtMs_ > 0) {
    if (why != nullptr) *why = "reboot_pending";
    return BleProtocol::kNotReady;
  }
  uint8_t status = BleProtocol::kOk;
  if (handle_ != handle) {
    if (why != nullptr) *why = "wrong_connection";
    return BleProtocol::kUnauthorized;
  }
  if (sessionId != 0 && sessionId_ != sessionId) {
    if (why != nullptr) *why = "session_mismatch";
    return BleProtocol::kInvalidArg;
  }
  (void)status;
  abortSession("user_abort", OtaEventKind::Aborted);
  return BleProtocol::kOk;
}

void OtaManager::onDataFrame(uint16_t handle, const uint8_t* frame, size_t len, int64_t now)
{
  if (state_ != Receiving) {
    return;
  }
  if (handle != handle_) {
    failError("wrong_connection");
    return;
  }
  if (frame == nullptr || len < 8) {
    failError("invalid_frame");
    return;
  }
  const uint32_t offset = readU32Le(frame);
  const uint16_t dataLen = readU16Le(frame + 4);
  if (len != 8u + static_cast<size_t>(dataLen) || dataLen == 0) {
    failError("invalid_frame");
    return;
  }
  const size_t crcOffset = 6u + dataLen;
  const uint16_t crc = readU16Le(frame + crcOffset);
  if (BleProtocol::crc16(frame, crcOffset) != crc) {
    failError("crc_error");
    return;
  }
  if (offset != received_) {
    failError("offset_mismatch");
    return;
  }
  if (static_cast<uint64_t>(offset) + dataLen > size_) {
    failError("size_overflow");
    return;
  }
  const uint8_t* data = frame + 6;
  const size_t written = backend_.write(data, dataLen);
  if (written != dataLen) {
    failError("flash_write_failed");
    return;
  }
  received_ += dataLen;
  written_ += static_cast<uint32_t>(written);
  lastDataMs_ = now;
  if (received_ - lastProgress_ >= kWindowBytes || received_ == size_) {
    lastProgress_ = received_;
    OtaEvent ev;
    ev.kind = OtaEventKind::Progress;
    ev.sessionId = sessionId_;
    ev.size = size_;
    ev.received = received_;
    ev.written = written_;
    ev.chunkMax = chunkMax_;
    ev.window = kWindowBytes;
    pushEvent(ev);
  }
}

void OtaManager::reportError(const char* reason, int64_t now)
{
  (void)now;
  if (state_ == Receiving) {
    failError(reason != nullptr ? reason : "internal");
  }
}

void OtaManager::onDisconnect(uint16_t handle, int64_t now)
{
  (void)now;
  if (state_ == Finished && rebootAtMs_ > 0) {
    // ota.apply 已受理，重启即将执行；链路断开不得回滚启动分区或取消重启
    return;
  }
  if (state_ != Idle && handle_ == handle) {
    abortSession("disconnected", OtaEventKind::Aborted);
  }
}

void OtaManager::poll(int64_t now)
{
  if (state_ == Receiving) {
    if (now - lastDataMs_ > static_cast<int64_t>(kDataTimeoutMs)) {
      failError("data_timeout");
      return;
    }
  }
  if (state_ == Finished && rebootAtMs_ > 0 && now >= rebootAtMs_) {
    rebootAtMs_ = 0;
    backend_.reboot();
  }
}

bool OtaManager::takeEvent(OtaEvent* out)
{
  if (out == nullptr || evtCount_ == 0) {
    return false;
  }
  *out = events_[evtHead_];
  evtHead_ = static_cast<uint8_t>((evtHead_ + 1u) % kEventQueueDepth);
  --evtCount_;
  return true;
}
