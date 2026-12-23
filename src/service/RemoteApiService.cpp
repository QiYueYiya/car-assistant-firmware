#include "RemoteApiService.h"

#include <stdio.h>
#include <string.h>

#include <Arduino.h>

#include "ble/AppGattService.h"
#include "ble/OtaGattService.h"
#include "console/Logger.h"
#include "storage/AutoConfigRepository.h"
#include "storage/KeyRepository.h"
#include "util/Hex.h"
#include "util/LegacyPwd.h"
#include "util/Names.h"
#include "util/Str.h"

namespace {

// 单轮主循环最多消费的 OTA_DATA 帧数，限制同步 Flash 写入对主循环的占用
constexpr size_t kMaxOtaFramesPerPoll = 8;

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

uint16_t readU16Le(const uint8_t* in)
{
  return static_cast<uint16_t>(in[0]) | static_cast<uint16_t>(static_cast<uint16_t>(in[1]) << 8);
}

bool optBool(const BleProtocol::TlvReader& tlv, uint8_t tag, bool def, bool* out, const char** reason,
             const char* invalidReason)
{
  if (!tlv.contains(tag)) {
    *out = def;
    return true;
  }
  if (!tlv.readBool(tag, out)) {
    if (reason != nullptr) {
      *reason = invalidReason;
    }
    return false;
  }
  return true;
}

bool requireU8(const BleProtocol::TlvReader& tlv, uint8_t tag, uint8_t* out, const char** reason,
               const char* invalidReason)
{
  if (!tlv.readU8(tag, out)) {
    if (reason != nullptr) {
      *reason = invalidReason;
    }
    return false;
  }
  return true;
}

bool requireU16(const BleProtocol::TlvReader& tlv, uint8_t tag, uint16_t* out, const char** reason,
                const char* invalidReason)
{
  if (!tlv.readU16(tag, out)) {
    if (reason != nullptr) {
      *reason = invalidReason;
    }
    return false;
  }
  return true;
}

bool requireU32(const BleProtocol::TlvReader& tlv, uint8_t tag, uint32_t* out, const char** reason,
                const char* invalidReason)
{
  if (!tlv.readU32(tag, out)) {
    if (reason != nullptr) {
      *reason = invalidReason;
    }
    return false;
  }
  return true;
}

bool requireI8(const BleProtocol::TlvReader& tlv, uint8_t tag, int8_t* out, const char** reason,
               const char* invalidReason)
{
  if (!tlv.readI8(tag, out)) {
    if (reason != nullptr) {
      *reason = invalidReason;
    }
    return false;
  }
  return true;
}

bool requireBool(const BleProtocol::TlvReader& tlv, uint8_t tag, bool* out, const char** reason,
                 const char* invalidReason)
{
  if (!tlv.readBool(tag, out)) {
    if (reason != nullptr) {
      *reason = invalidReason;
    }
    return false;
  }
  return true;
}

}  // namespace

RemoteApiService::RemoteApiService(const Deps& deps) : d_(deps) {}

bool RemoteApiService::authorizeThunk(void* ctx, uint16_t handle)
{
  return static_cast<RemoteApiService*>(ctx)->authorize(handle);
}

void RemoteApiService::logSinkThunk(void* ctx, int level, const char* tag, const char* message)
{
  static_cast<RemoteApiService*>(ctx)->handleLogSink(level, tag, message);
}

bool RemoteApiService::authorize(uint16_t handle) const
{
  if (d_.phone == nullptr || !d_.phone->started()) {
    return false;
  }
  if (!d_.phone->isSecure(handle)) {
    return false;
  }
  return d_.phone->bondIdForHandle(handle) != 0;
}

void RemoteApiService::syncOtaBusy()
{
  if (d_.phone != nullptr && d_.ota != nullptr) {
    d_.phone->setOtaBusy(d_.ota->active());
  }
}

void RemoteApiService::logRejected(const char* what, uint16_t handle)
{
  const uint32_t now = static_cast<uint32_t>(millis());
  if (lastRejectLogMs_ != 0 && static_cast<uint32_t>(now - lastRejectLogMs_) < 1000u &&
      lastRejectHandle_ == handle) {
    return;
  }
  lastRejectLogMs_ = now;
  lastRejectHandle_ = handle;
  if (d_.logger != nullptr) {
    d_.logger->warn("app", "rejected unauthenticated %s handle=%u", what, static_cast<unsigned>(handle));
  }
}

void RemoteApiService::audit(const char* action, uint16_t handle, const char* result)
{
  if (d_.logger == nullptr) {
    return;
  }
  const uint16_t bondId = d_.phone != nullptr ? d_.phone->bondIdForHandle(handle) : 0;
  d_.logger->info("audit", "%s handle=%u bond=%u result=%s", action, static_cast<unsigned>(handle),
                  static_cast<unsigned>(bondId), result != nullptr ? result : "ok");
}

void RemoteApiService::begin()
{
  if (d_.appGatt != nullptr) {
    d_.appGatt->setWriteAuthorizer(this, &RemoteApiService::authorizeThunk);
  }
  if (d_.otaGatt != nullptr) {
    d_.otaGatt->setWriteAuthorizer(this, &RemoteApiService::authorizeThunk);
  }
  if (d_.logger != nullptr) {
    logStreamLevel_ = static_cast<uint8_t>(d_.logger->level());
    d_.logger->setEventSink(this, &RemoteApiService::logSinkThunk);
  }
  syncOtaBusy();
}

void RemoteApiService::poll(int64_t now)
{
  if (d_.appGatt != nullptr) {
    while (d_.appGatt->takeInput(&appInputScratch_)) {
      handleAppInput(appInputScratch_, now);
    }
  }
  if (d_.otaGatt != nullptr) {
    while (d_.otaGatt->takeInput(&otaCtrlScratch_)) {
      handleOtaCtrlInput(otaCtrlScratch_, now);
    }
    size_t frames = 0;
    while (frames < kMaxOtaFramesPerPoll && d_.otaGatt->popData(&otaDataScratch_)) {
      ++frames;
      if (d_.ota == nullptr || !d_.ota->receiving()) {
        continue;
      }
      if (!authorize(otaDataScratch_.handle)) {
        continue;
      }
      if (d_.phone != nullptr) {
        d_.phone->setAppSession(otaDataScratch_.handle, true);
      }
      d_.ota->onDataFrame(otaDataScratch_.handle, otaDataScratch_.data, otaDataScratch_.len, now);
    }
    const bool overflow = d_.otaGatt->takeOverflow();
    if (overflow && d_.ota != nullptr && d_.ota->receiving()) {
      d_.ota->reportError("buffer_overflow", now);
    }
  }
  if (d_.ota != nullptr) {
    const bool wasActive = d_.ota->active();
    d_.ota->poll(now);
    if (wasActive && !d_.ota->active() && d_.otaGatt != nullptr) {
      d_.otaGatt->clearData();
    }
    syncOtaBusy();
  }
  if (rebootAtMs_ > 0 && now >= rebootAtMs_) {
    rebootAtMs_ = 0;
    rebootDue_ = true;
  }
}

bool RemoteApiService::takeRebootDue()
{
  const bool due = rebootDue_;
  rebootDue_ = false;
  return due;
}

void RemoteApiService::handleAppInput(const AppGattService::InputEvent& in, int64_t now)
{
  if (d_.appGatt == nullptr) {
    return;
  }
  if (!authorize(in.handle)) {
    logRejected(in.kind == AppGattService::InputEvtSubscribe ? "evt_subscribe" : "cmd_write", in.handle);
    if (in.kind == AppGattService::InputEvtSubscribe) {
      d_.appGatt->markSubscribed(in.handle, false);
    }
    return;
  }
  if (d_.phone != nullptr) {
    d_.phone->setAppSession(in.handle, true);
  }
  if (in.kind == AppGattService::InputEvtSubscribe) {
    d_.appGatt->markSubscribed(in.handle, in.subValue != 0);
    return;
  }
  processFrame(*d_.appGatt, false, in.handle, in.data, in.len, now);
}

void RemoteApiService::handleOtaCtrlInput(const OtaGattService::CtrlEvent& in, int64_t now)
{
  if (d_.otaGatt == nullptr) {
    return;
  }
  if (!authorize(in.handle)) {
    logRejected(in.kind == OtaGattService::InputCtrlSubscribe ? "ota_subscribe" : "ota_ctrl_write", in.handle);
    if (in.kind == OtaGattService::InputCtrlSubscribe) {
      d_.otaGatt->markSubscribed(in.handle, false);
    }
    return;
  }
  if (d_.phone != nullptr) {
    d_.phone->setAppSession(in.handle, true);
  }
  if (in.kind == OtaGattService::InputCtrlSubscribe) {
    d_.otaGatt->markSubscribed(in.handle, in.subValue != 0);
    return;
  }
  processFrame(*d_.otaGatt, true, in.handle, in.data, in.len, now);
}

template <typename Service>
bool RemoteApiService::sendError(Service& svc, uint16_t handle, uint8_t status, uint16_t seq, uint16_t opcode,
                                 const char* reason)
{
  uint8_t buf[96] = {};
  TlvWriter w(buf, sizeof(buf));
  if (reason != nullptr) {
    w.addString(BleProtocol::kTagReason, reason);
  }
  return svc.sendResponse(handle, status, seq, opcode, w.data(), w.size());
}

template <typename Service>
void RemoteApiService::finishResponse(Service& svc, uint16_t handle, uint16_t seq, uint16_t opcode, uint8_t status,
                                      const char* reason, TlvWriter& writer)
{
  if (status != BleProtocol::kOk && reason != nullptr) {
    if (!writer.addString(BleProtocol::kTagReason, reason)) {
      uint8_t buf[96] = {};
      TlvWriter err(buf, sizeof(buf));
      err.addString(BleProtocol::kTagReason, reason);
      svc.sendResponse(handle, status, seq, opcode, err.data(), err.size());
      return;
    }
  }
  svc.sendResponse(handle, status, seq, opcode, writer.data(), writer.size());
}

template <typename Service>
void RemoteApiService::processFrame(Service& svc, bool otaChannel, uint16_t handle, const uint8_t* data, size_t len,
                                    int64_t now)
{
  if (data == nullptr || len == 0) {
    sendError(svc, handle, BleProtocol::kInvalidArg, 0, 0, "empty_frame");
    return;
  }
  if (len >= BleProtocol::kHeaderSize && data[0] != BleProtocol::kVersion) {
    const uint16_t plen = readU16Le(data + 8);
    if (len == BleProtocol::kFrameOverhead + static_cast<size_t>(plen)) {
      const size_t crcOffset = BleProtocol::kHeaderSize + static_cast<size_t>(plen);
      const uint16_t expected = BleProtocol::crc16(data, crcOffset);
      const uint16_t actual = readU16Le(data + crcOffset);
      if (expected == actual) {
        sendError(svc, handle, BleProtocol::kUnsupported, readU16Le(data + 4), readU16Le(data + 6),
                  "version_mismatch");
      }
    }
    return;
  }
  BleProtocol::FrameView frame;
  if (!BleProtocol::decodeFrame(data, len, &frame)) {
    // 损坏帧静默丢弃，避免异常流量触发大量通知
    return;
  }
  if (frame.type != BleProtocol::kTypeRequest) {
    sendError(svc, handle, BleProtocol::kInvalidArg, frame.seq, frame.opcode, "unexpected_type");
    return;
  }
  ReassemblyState& rs = otaChannel ? reasmOta_ : reasmApp_;
  if (rs.reasm.active() && rs.handle != handle) {
    rs.reasm.reset();
  }
  const char* why = nullptr;
  uint8_t rstatus = BleProtocol::kOk;
  const BleProtocol::Reassembler::Result result = rs.reasm.feed(frame, &why, &rstatus);
  if (result == BleProtocol::Reassembler::kError) {
    sendError(svc, handle, rstatus, frame.seq, frame.opcode, why != nullptr ? why : "bad_frame");
    rs.reasm.reset();
    return;
  }
  if (result == BleProtocol::Reassembler::kNone) {
    rs.handle = handle;
    return;
  }
  rs.handle = handle;
  const uint16_t seq = rs.reasm.seq();
  const uint16_t opcode = rs.reasm.opcode();
  const uint8_t* msg = rs.reasm.data();
  const size_t msgLen = rs.reasm.size();
  BleProtocol::TlvReader& tlv = tlvScratch_;
  const char* tlvWhy = nullptr;
  if (!tlv.parse(msg, msgLen, &tlvWhy)) {
    sendError(svc, handle, BleProtocol::kInvalidArg, seq, opcode, tlvWhy != nullptr ? tlvWhy : "invalid_tlv");
    rs.reasm.reset();
    return;
  }
  TlvWriter w(respBuf_, sizeof(respBuf_));
  const char* reason = nullptr;
  uint8_t status = dispatch(otaChannel, handle, seq, opcode, tlv, w, reason, now);
  if (!w.ok()) {
    w.reset();
    status = BleProtocol::kInternal;
    reason = "response_overflow";
  }
  finishResponse(svc, handle, seq, opcode, status, reason, w);
  rs.reasm.reset();
}

uint8_t RemoteApiService::dispatch(bool otaChannel, uint16_t handle, uint16_t seq, uint16_t opcode,
                                   const TlvReader& tlv, TlvWriter& w, const char*& reason, int64_t now)
{
  (void)seq;
  reason = nullptr;
  if (!otaChannel) {
    if (opcode >= 0x0700 && opcode <= 0x07FF) {
      reason = "wrong_channel";
      return BleProtocol::kUnsupported;
    }
    if (d_.ota != nullptr && d_.ota->active()) {
      switch (opcode) {
        case kOpSystemReboot:
        case kOpSystemFactoryReset:
        case kOpControlUnlock:
        case kOpControlLock:
        case kOpControlAc:
        case kOpControlPowerOff:
        case kOpControlCloseWindows:
        case kOpControlOpenTrunk:
        case kOpControlSetStay:
        case kOpControlCancel:
        case kOpControlLockState:
        case kOpKeySetLegacy:
        case kOpKeySetDk:
        case kOpKeySetFamily:
        case kOpKeyClear:
        case kOpBlePairStart:
        case kOpBlePairStop:
        case kOpBleBondRemove:
        case kOpAutoSetConfig:
        case kOpAutoReset:
          reason = "ota_busy";
          return BleProtocol::kBusy;
        default:
          break;
      }
    }
  } else if (opcode < 0x0700 || opcode > 0x07FF) {
    reason = "wrong_channel";
    return BleProtocol::kUnsupported;
  }

  switch (static_cast<uint16_t>(opcode & 0xFF00u)) {
    case 0x0100:
      return handleSystem(opcode, tlv, w, reason, handle, now);
    case 0x0200:
      return handleControl(opcode, tlv, w, reason, now);
    case 0x0300:
      return handleKey(opcode, tlv, w, reason, handle);
    case 0x0400:
      return handleBle(opcode, tlv, w, reason, now, handle);
    case 0x0500:
      return handleAuto(opcode, tlv, w, reason, now, handle);
    case 0x0600:
      return handleLog(opcode, tlv, w, reason);
    case 0x0700:
      return handleOta(opcode, tlv, w, reason, handle, now);
    default:
      reason = "unknown_opcode";
      return BleProtocol::kUnsupported;
  }
}

// ---------------------------------------------------------------------------
// 编码辅助
// ---------------------------------------------------------------------------

void RemoteApiService::appendInfo(TlvWriter& w, uint16_t handle)
{
  w.addU8(0x01, BleProtocol::kVersion);
  w.addString(0x02, CONSOLE_APP_VERSION);
  w.addString(0x03, d_.phone != nullptr ? d_.phone->deviceName() : "");
  uint32_t caps = kCapControl | kCapKey | kCapAuto | kCapBleManage | kCapLog | kCapOta | kCapProximityScan;
  w.addU32(0x04, caps);
  const size_t maxPayload = d_.appGatt != nullptr ? d_.appGatt->maxFramePayload(handle) : 8;
  w.addU16(0x05, static_cast<uint16_t>(maxPayload));
  w.addU16(0x06, static_cast<uint16_t>(BleProtocol::kMaxMessage));
  w.addU32(0x07, d_.ota != nullptr ? static_cast<uint32_t>(d_.ota->maxImageSize()) : 0u);
  w.addBool(0x08, d_.ota != nullptr ? d_.ota->sha256Supported() : false);
  w.addString(0x09, d_.ota != nullptr ? d_.ota->runningPartition() : "unknown");
  // 设备类型（esp32c3 / esp32s3）：APP 据此从 GitHub Release 选择对应固件包
  w.addString(0x0A, CONSOLE_BOARD_NAME);
}

void RemoteApiService::appendResult(TlvWriter& w, bool available, const BydResultInfo& r)
{
  w.addBool(0x10, available);
  if (!available) {
    return;
  }
  w.addU8(0x11, r.command);
  w.addString(0x12, resultName(r.result));
  w.addString(0x13, reasonName(r.reason));
  w.addU8(0x14, r.reject_code);
  w.addString(0x15, verdictName(r.verdict));
  w.addString(0x16, lockStateName(r.lock_state));
  w.addU32(0x17, r.elapsed_ms);
  w.addBool(0x18, r.ac_attempted);
  w.addString(0x19, r.ac_attempted ? resultName(r.ac_result) : "none");
}

void RemoteApiService::appendStatus(TlvWriter& w, uint16_t handle, int64_t now)
{
  (void)handle;
  w.addBool(0x01, d_.control != nullptr && d_.control->started());
  w.addString(0x02, d_.control != nullptr ? stateName(d_.control->state()) : "unknown");
  w.addBool(0x03, d_.control != nullptr && d_.control->busy());
  const bool hasResult = d_.control != nullptr && d_.control->hasLastResult();
  BydResultInfo result = {};
  if (hasResult) {
    result = d_.control->lastResult();
  }
  appendResult(w, hasResult, result);
  w.addString(0x20, d_.keys != nullptr ? keyFamilyName(d_.keys->family()) : "unknown");
  w.addBool(0x21, d_.keys != nullptr && d_.keys->hasLegacy());
  w.addBool(0x22, d_.keys != nullptr && d_.keys->hasDk());
  w.addString(0x30, d_.phone != nullptr ? d_.phone->deviceName() : "");
  w.addString(0x31, d_.phone != nullptr ? d_.phone->advModeName() : "off");
  w.addString(0x32, d_.phone != nullptr ? d_.phone->pairModeName() : "off");
  w.addString(0x33, d_.phone != nullptr ? d_.phone->phoneStateName() : "off");
  w.addBool(0x34, d_.phone != nullptr && d_.phone->pairingWindowActive());
  w.addI32(0x35, d_.phone != nullptr ? d_.phone->pairingRemainingSeconds(now) : 0);
  w.addU8(0x36, d_.phone != nullptr ? static_cast<uint8_t>(d_.phone->bondCount()) : 0u);
  w.addU8(0x37, d_.phone != nullptr ? static_cast<uint8_t>(d_.phone->onlineCount()) : 0u);
  w.addU8(0x38, d_.phone != nullptr ? static_cast<uint8_t>(d_.phone->hidReadyCount()) : 0u);
  w.addU8(0x39, d_.phone != nullptr ? static_cast<uint8_t>(d_.phone->appSessionCount()) : 0u);
  w.addI8(0x3A, d_.phone != nullptr ? static_cast<int8_t>(d_.phone->primaryRssi()) : static_cast<int8_t>(0));
  w.addBool(0x3B, d_.phone != nullptr && d_.phone->otaBusy());
  w.addU32(0x3C, d_.phone != nullptr ? d_.phone->droppedEvents() : 0u);
  if (d_.proximity != nullptr) {
    w.addString(0x40, d_.proximity->zoneName());
    w.addString(0x41, d_.proximity->stateName());
    w.addString(0x42, d_.proximity->detail(now));
    w.addI32(0x43, d_.proximity->cooldownSeconds(now));
    w.addBool(0x44, d_.proximity->stayActive(now));
    w.addU32(0x45, d_.proximity->stayRemainingSec(now));
    w.addU16(0x46, d_.proximity->stayMinutes());
    w.addU32(0x47, d_.proximity->droppedEvents());
    uint8_t nested[128] = {};
    TlvWriter nw(nested, sizeof(nested));
    appendAutoConfig(nw, d_.proximity->config());
    if (nw.ok()) {
      w.addBytes(0x60, nested, nw.size());
    }
  }
  w.addString(0x70, d_.ota != nullptr ? d_.ota->stateName() : "idle");
}

void RemoteApiService::appendKeyStatus(TlvWriter& w)
{
  if (d_.keys == nullptr) {
    return;
  }
  w.addString(0x01, keyFamilyName(d_.keys->family()));
  w.addBool(0x02, d_.keys->hasLegacy());
  w.addBool(0x03, d_.keys->hasDk());
  if (d_.keys->hasLegacy()) {
    BydLegacyKey legacy = {};
    if (d_.keys->loadLegacy(&legacy)) {
      char masked[24] = {};
      HexUtil::formatMacMasked(legacy.mac, masked, sizeof(masked));
      w.addString(0x04, masked);
      w.addU8(0x05, legacy.addr_type);
      w.addString(0x06, "***********");
    }
  }
  if (d_.keys->hasDk()) {
    BydDkKey dk = {};
    if (d_.keys->loadDk(&dk)) {
      char masked[24] = {};
      HexUtil::formatMacMasked(dk.mac, masked, sizeof(masked));
      w.addString(0x07, masked);
      w.addU8(0x08, dk.addr_type);
      w.addU8(0x09, dk.key_slot);
      w.addU8(0x0A, dk.dk_len);
    }
  }
}

void RemoteApiService::appendBleStatus(TlvWriter& w, int64_t now)
{
  if (d_.phone == nullptr) {
    return;
  }
  w.addString(0x01, d_.phone->deviceName());
  w.addString(0x02, d_.phone->advModeName());
  w.addString(0x03, d_.phone->pairModeName());
  w.addString(0x04, d_.phone->phoneStateName());
  w.addBool(0x05, d_.phone->pairingWindowActive());
  w.addI32(0x06, d_.phone->pairingRemainingSeconds(now));
  w.addU8(0x07, static_cast<uint8_t>(d_.phone->bondCount()));
  w.addU8(0x08, static_cast<uint8_t>(CONSOLE_PHONE_MAX_BONDS));
  w.addU8(0x09, static_cast<uint8_t>(d_.phone->onlineCount()));
  w.addU8(0x0A, static_cast<uint8_t>(d_.phone->hidReadyCount()));
  w.addU8(0x0B, static_cast<uint8_t>(d_.phone->appSessionCount()));
  w.addI8(0x0C, static_cast<int8_t>(d_.phone->primaryRssi()));
  w.addBool(0x0D, d_.phone->otaBusy());
  w.addU32(0x0E, d_.phone->droppedEvents());
}

void RemoteApiService::appendAutoConfig(TlvWriter& w, const AutoConfig& cfg)
{
  w.addBool(0x01, cfg.auto_unlock != 0);
  w.addBool(0x02, cfg.auto_lock != 0);
  w.addBool(0x04, cfg.unlock_ac != 0);
  w.addBool(0x05, cfg.lock_power_off != 0);
  w.addBool(0x06, cfg.lock_close_windows != 0);
  w.addU8(0x07, cfg.power_cmd);
  w.addU8(0x08, cfg.window_cmd);
  w.addI8(0x09, cfg.near);
  w.addI8(0x0A, cfg.far);
  w.addU16(0x0B, cfg.cooldown_s);
  w.addU16(0x0C, cfg.timeout_s);
  w.addU8(0x0D, cfg.near_samples);
  w.addBool(0x0E, cfg.auto_enabled != 0);
  w.addU8(0x0F, cfg.far_samples);
  w.addU16(0x10, cfg.lock_step_ms);
}

void RemoteApiService::appendAutoStatus(TlvWriter& w, int64_t now)
{
  if (d_.proximity == nullptr) {
    return;
  }
  w.addString(0x01, d_.proximity->zoneName());
  w.addString(0x02, d_.proximity->stateName());
  w.addString(0x03, d_.proximity->detail(now));
  w.addI32(0x04, d_.proximity->cooldownSeconds(now));
  w.addBool(0x05, d_.proximity->started());
  w.addBool(0x06, d_.proximity->paused());
  w.addBool(0x07, d_.proximity->stayActive(now));
  w.addU32(0x08, d_.proximity->stayRemainingSec(now));
  w.addU16(0x09, d_.proximity->stayMinutes());
  w.addU32(0x0A, d_.proximity->droppedEvents());
}

void RemoteApiService::appendOtaInfo(TlvWriter& w)
{
  if (d_.ota == nullptr) {
    return;
  }
  w.addString(0x01, CONSOLE_APP_VERSION);
  w.addString(0x02, d_.ota->runningPartition());
  w.addU32(0x03, static_cast<uint32_t>(d_.ota->maxImageSize()));
  w.addBool(0x04, d_.ota->sha256Supported());
  w.addString(0x05, d_.ota->stateName());
  w.addU32(0x06, d_.ota->sessionId());
  w.addU32(0x07, d_.ota->size());
  w.addU32(0x08, d_.ota->received());
  w.addU32(0x09, d_.ota->written());
  w.addU16(0x0A, d_.ota->chunkMax());
  w.addU32(0x0B, d_.ota->window());
}

void RemoteApiService::appendAccept(TlvWriter& w, BydAccept accept)
{
  w.addBool(0x01, accept == BYD_ACCEPT_ACCEPTED);
  w.addString(0x02, acceptName(accept));
}

uint8_t RemoteApiService::mapAcceptStatus(BydAccept accept, const char*& reason) const
{
  switch (accept) {
    case BYD_ACCEPT_ACCEPTED:
      return BleProtocol::kOk;
    case BYD_ACCEPT_BUSY:
      reason = "busy";
      return BleProtocol::kBusy;
    case BYD_ACCEPT_QUEUE_FULL:
      reason = "queue_full";
      return BleProtocol::kBusy;
    case BYD_ACCEPT_INVALID_ARG:
      reason = "invalid_arg";
      return BleProtocol::kInvalidArg;
    case BYD_ACCEPT_NOT_CONFIGURED:
      reason = "not_configured";
      return BleProtocol::kNotReady;
    default:
      reason = "unknown";
      return BleProtocol::kInternal;
  }
}

uint8_t RemoteApiService::mapPairFail(const char* why, const char*& reason) const
{
  reason = why != nullptr ? why : "pair_rejected";
  if (strcmp(reason, "ble_not_started") == 0) {
    return BleProtocol::kNotReady;
  }
  if (strcmp(reason, "ota_busy") == 0 || strcmp(reason, "confirm_busy") == 0 ||
      strcmp(reason, "bond_store_full") == 0) {
    return BleProtocol::kBusy;
  }
  return BleProtocol::kInternal;
}

// ---------------------------------------------------------------------------
// 请求处理
// ---------------------------------------------------------------------------

uint8_t RemoteApiService::handleSystem(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason,
                                       uint16_t handle, int64_t now)
{
  switch (opcode) {
    case kOpSystemHello:
    case kOpSystemInfo:
      appendInfo(w, handle);
      return BleProtocol::kOk;

    case kOpSystemStatus:
      appendStatus(w, handle, now);
      return BleProtocol::kOk;

    case kOpSystemReboot: {
      (void)tlv;
      audit("system.reboot", handle, "ok");
      const uint32_t delayMs = 200;
      rebootAtMs_ = now + static_cast<int64_t>(delayMs);
      w.addU32(0x01, delayMs);
      return BleProtocol::kOk;
    }

    case kOpSystemFactoryReset: {
      bool confirm = false;
      if (!tlv.readBool(0x01, &confirm) || !confirm) {
        reason = "confirm_required";
        return BleProtocol::kInvalidArg;
      }
      if (d_.phone == nullptr || !d_.phone->started()) {
        reason = "ble_not_started";
        return BleProtocol::kNotReady;
      }
      if (d_.keys == nullptr) {
        reason = "storage_unavailable";
        return BleProtocol::kNotReady;
      }
      const size_t bonds = d_.phone->bondCount();
      if (bonds > 0) {
        const char* why = nullptr;
        if (!d_.phone->deleteAllBonds(&why)) {
          reason = why != nullptr ? why : "delete_failed";
          if (strcmp(reason, "ota_busy") == 0 || strcmp(reason, "confirm_busy") == 0) {
            return BleProtocol::kBusy;
          }
          if (strcmp(reason, "delete_failed") == 0) {
            return BleProtocol::kStorageError;
          }
          return BleProtocol::kInternal;
        }
      }
      if (!d_.keys->wipeAll()) {
        reason = "nvs_clear_failed";
        return BleProtocol::kStorageError;
      }
      audit("system.factory_reset", handle, "ok");
      const uint32_t delayMs = 300;
      rebootAtMs_ = now + static_cast<int64_t>(delayMs);
      w.addU32(0x01, static_cast<uint32_t>(bonds));
      w.addU32(0x02, delayMs);
      return BleProtocol::kOk;
    }

    default:
      reason = "unknown_opcode";
      return BleProtocol::kUnsupported;
  }
}

uint8_t RemoteApiService::handleControl(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason,
                                        int64_t now)
{
  if (d_.control == nullptr || !d_.control->started()) {
    reason = "control_not_started";
    return BleProtocol::kNotReady;
  }

  switch (opcode) {
    case kOpControlUnlock: {
      bool ac = false;
      if (!optBool(tlv, 0x01, false, &ac, &reason, "invalid_ac")) {
        return BleProtocol::kInvalidArg;
      }
      BydUnlockOptions opt = {};
      opt.ac_after = ac;
      const BydAccept accept = d_.control->unlock(opt);
      appendAccept(w, accept);
      return mapAcceptStatus(accept, reason);
    }

    case kOpControlLock: {
      bool powerOff = false;
      bool closeWindows = false;
      if (!optBool(tlv, 0x01, false, &powerOff, &reason, "invalid_power_off")) {
        return BleProtocol::kInvalidArg;
      }
      if (!optBool(tlv, 0x02, false, &closeWindows, &reason, "invalid_close_windows")) {
        return BleProtocol::kInvalidArg;
      }
      bool havePower = tlv.contains(0x03);
      uint8_t powerCmd = 0;
      if (havePower && !tlv.readU8(0x03, &powerCmd)) {
        reason = "invalid_power_cmd";
        return BleProtocol::kInvalidArg;
      }
      bool haveWindow = tlv.contains(0x04);
      uint8_t windowCmd = 0;
      if (haveWindow && !tlv.readU8(0x04, &windowCmd)) {
        reason = "invalid_window_cmd";
        return BleProtocol::kInvalidArg;
      }
      if (havePower && powerCmd != 0x08 && powerCmd != 0x09) {
        reason = "invalid_power_cmd";
        return BleProtocol::kInvalidArg;
      }
      if (haveWindow && windowCmd != 0x0C && windowCmd != 0x0B) {
        reason = "invalid_window_cmd";
        return BleProtocol::kInvalidArg;
      }
      if (havePower && !powerOff) {
        reason = "power_cmd_requires_power_off";
        return BleProtocol::kInvalidArg;
      }
      if (haveWindow && !closeWindows) {
        reason = "window_cmd_requires_close_windows";
        return BleProtocol::kInvalidArg;
      }
      BydLockOptions opt = {};
      opt.lock_step_ms = static_cast<uint16_t>(PROXIMITY_LOCK_STEP_DEFAULT_MS);
      opt.power_off = powerOff;
      opt.close_windows = closeWindows;
      if (havePower) {
        opt.power_cmd = powerCmd;
      }
      if (haveWindow) {
        opt.window_cmd = windowCmd;
      }
      const BydAccept accept = d_.control->lock(opt);
      appendAccept(w, accept);
      return mapAcceptStatus(accept, reason);
    }

    case kOpControlAc: {
      const BydAccept accept = d_.control->acOn();
      appendAccept(w, accept);
      return mapAcceptStatus(accept, reason);
    }

    case kOpControlPowerOff: {
      const BydAccept accept = d_.control->powerOff();
      appendAccept(w, accept);
      return mapAcceptStatus(accept, reason);
    }

    case kOpControlCloseWindows: {
      const BydAccept accept = d_.control->closeWindows();
      appendAccept(w, accept);
      return mapAcceptStatus(accept, reason);
    }

    case kOpControlOpenTrunk: {
      const BydAccept accept = d_.control->openTrunk();
      appendAccept(w, accept);
      return mapAcceptStatus(accept, reason);
    }

    case kOpControlSetStay: {
      if (d_.proximity == nullptr) {
        reason = "proximity_unavailable";
        return BleProtocol::kNotReady;
      }
      bool enabled = false;
      if (!requireBool(tlv, 0x01, &enabled, &reason, "invalid_stay_enabled")) {
        return BleProtocol::kInvalidArg;
      }
      uint16_t minutes = d_.proximity->stayMinutes();
      if (enabled) {
        if (!requireU16(tlv, 0x02, &minutes, &reason, "invalid_stay_minutes")) {
          return BleProtocol::kInvalidArg;
        }
        if (minutes < PROXIMITY_STAY_MIN_MINUTES || minutes > PROXIMITY_STAY_MAX_MINUTES) {
          reason = "invalid_stay_minutes";
          return BleProtocol::kInvalidArg;
        }
      }
      if (d_.ota != nullptr && d_.ota->active()) {
        reason = "ota_busy";
        return BleProtocol::kBusy;
      }
      if (d_.phone != nullptr && (d_.phone->pairingWindowActive() || d_.phone->confirmationPending())) {
        reason = "busy";
        return BleProtocol::kBusy;
      }
      if (d_.control != nullptr && d_.control->busy()) {
        reason = "busy";
        return BleProtocol::kBusy;
      }
      const char* why = nullptr;
      if (!d_.proximity->setStay(enabled, minutes, now, &why)) {
        reason = why != nullptr ? why : "stay_failed";
        return BleProtocol::kInvalidArg;
      }
      w.addBool(0x01, d_.proximity->stayActive(now));
      w.addU32(0x02, d_.proximity->stayRemainingSec(now));
      w.addU16(0x03, d_.proximity->stayMinutes());
      return BleProtocol::kOk;
    }

    case kOpControlCancel: {
      d_.control->cancel();
      appendAccept(w, BYD_ACCEPT_ACCEPTED);
      return BleProtocol::kOk;
    }

    case kOpControlLockState: {
      uint32_t timeout = 0;
      if (tlv.contains(0x01)) {
        if (!tlv.readU32(0x01, &timeout)) {
          reason = "invalid_timeout_ms";
          return BleProtocol::kInvalidArg;
        }
        if (timeout != 0 && (timeout < 1000u || timeout > 15000u)) {
          reason = "timeout_out_of_range";
          return BleProtocol::kInvalidArg;
        }
      }
      const BydAccept accept = d_.control->requestLockState(timeout);
      appendAccept(w, accept);
      return mapAcceptStatus(accept, reason);
    }

    case kOpControlGetResult: {
      appendResult(w, d_.control->hasLastResult(), d_.control->lastResult());
      return BleProtocol::kOk;
    }

    default:
      reason = "unknown_opcode";
      return BleProtocol::kUnsupported;
  }
}

uint8_t RemoteApiService::handleKey(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason,
                                    uint16_t handle)
{
  if (d_.keys == nullptr) {
    reason = "storage_unavailable";
    return BleProtocol::kNotReady;
  }

  switch (opcode) {
    case kOpKeyGetStatus:
      appendKeyStatus(w);
      return BleProtocol::kOk;

    case kOpKeySetLegacy: {
      char mac[24] = {};
      char uid[16] = {};
      char pwd[40] = {};
      uint8_t addrType = 0;
      if (!tlv.readString(0x01, mac, sizeof(mac))) {
        reason = "invalid_mac";
        return BleProtocol::kInvalidArg;
      }
      if (!requireU8(tlv, 0x02, &addrType, &reason, "invalid_addr_type")) {
        return BleProtocol::kInvalidArg;
      }
      if (!tlv.readString(0x03, uid, sizeof(uid))) {
        reason = "invalid_uid";
        return BleProtocol::kInvalidArg;
      }
      if (!tlv.readString(0x04, pwd, sizeof(pwd))) {
        reason = "invalid_pwd28";
        return BleProtocol::kInvalidArg;
      }
      uint8_t macBytes[BYD_MAC_LEN] = {};
      if (!HexUtil::parseMac(mac, macBytes)) {
        memset(pwd, 0, sizeof(pwd));
        reason = "invalid_mac";
        return BleProtocol::kInvalidArg;
      }
      if (addrType > 1) {
        memset(pwd, 0, sizeof(pwd));
        reason = "invalid_addr_type";
        return BleProtocol::kInvalidArg;
      }
      if (strlen(uid) != BYD_LEGACY_UID_LEN) {
        memset(pwd, 0, sizeof(pwd));
        reason = "uid_length_must_be_11";
        return BleProtocol::kInvalidArg;
      }
      if (strlen(pwd) != LegacyPwd::kHexLen) {
        memset(pwd, 0, sizeof(pwd));
        reason = "pwd_length_must_be_28";
        return BleProtocol::kInvalidArg;
      }
      const char* why = nullptr;
      if (!LegacyPwd::validateHex28(pwd, &why)) {
        memset(pwd, 0, sizeof(pwd));
        reason = why != nullptr ? why : "pwd_not_hex";
        return BleProtocol::kInvalidArg;
      }
      BydLegacyKey key = {};
      memcpy(key.mac, macBytes, BYD_MAC_LEN);
      key.addr_type = addrType;
      memcpy(key.uid, uid, BYD_LEGACY_UID_LEN);
      if (!bydLegacyKeySetPwd(key, pwd)) {
        memset(pwd, 0, sizeof(pwd));
        memset(&key, 0, sizeof(key));
        reason = "pwd_not_hex";
        return BleProtocol::kInvalidArg;
      }
      memset(pwd, 0, sizeof(pwd));
      why = nullptr;
      const bool saved = d_.keys->saveLegacy(key, &why);
      memset(&key, 0, sizeof(key));
      if (!saved) {
        reason = why != nullptr ? why : "key_rejected";
        if (strcmp(reason, "nvs_write_failed") == 0) {
          return BleProtocol::kStorageError;
        }
        if (strcmp(reason, "control_rejected_key") == 0) {
          return BleProtocol::kInternal;
        }
        return BleProtocol::kInvalidArg;
      }
      audit("key.set_legacy", handle, "ok");
      appendKeyStatus(w);
      return BleProtocol::kOk;
    }

    case kOpKeySetDk: {
      char mac[24] = {};
      char hex[80] = {};
      uint8_t addrType = 0;
      uint8_t slot = 0;
      if (!tlv.readString(0x01, mac, sizeof(mac))) {
        reason = "invalid_mac";
        return BleProtocol::kInvalidArg;
      }
      if (!requireU8(tlv, 0x02, &addrType, &reason, "invalid_addr_type")) {
        return BleProtocol::kInvalidArg;
      }
      if (!requireU8(tlv, 0x05, &slot, &reason, "invalid_slot")) {
        return BleProtocol::kInvalidArg;
      }
      if (!tlv.readString(0x06, hex, sizeof(hex))) {
        reason = "invalid_dk_hex";
        return BleProtocol::kInvalidArg;
      }
      uint8_t macBytes[BYD_MAC_LEN] = {};
      if (!HexUtil::parseMac(mac, macBytes)) {
        reason = "invalid_mac";
        return BleProtocol::kInvalidArg;
      }
      if (addrType > 1) {
        reason = "invalid_addr_type";
        return BleProtocol::kInvalidArg;
      }
      uint8_t dkBytes[BYD_DK_MAX_LEN] = {};
      size_t dkLen = 0;
      if (!HexUtil::parseHexBytes(hex, dkBytes, sizeof(dkBytes), &dkLen) || dkLen == 0) {
        memset(dkBytes, 0, sizeof(dkBytes));
        reason = "invalid_dk_hex";
        return BleProtocol::kInvalidArg;
      }
      BydDkKey key = {};
      memcpy(key.mac, macBytes, BYD_MAC_LEN);
      key.addr_type = addrType;
      key.key_slot = slot;
      key.dk_len = static_cast<uint8_t>(dkLen);
      memcpy(key.dk, dkBytes, dkLen);
      memset(dkBytes, 0, sizeof(dkBytes));
      const char* why = nullptr;
      const bool saved = d_.keys->saveDk(key, &why);
      memset(&key, 0, sizeof(key));
      if (!saved) {
        reason = why != nullptr ? why : "key_rejected";
        if (strcmp(reason, "nvs_write_failed") == 0) {
          return BleProtocol::kStorageError;
        }
        if (strcmp(reason, "control_rejected_key") == 0) {
          return BleProtocol::kInternal;
        }
        return BleProtocol::kInvalidArg;
      }
      audit("key.set_dk", handle, "ok");
      appendKeyStatus(w);
      return BleProtocol::kOk;
    }

    case kOpKeySetFamily: {
      char family[16] = {};
      if (!tlv.readString(0x01, family, sizeof(family))) {
        reason = "invalid_family";
        return BleProtocol::kInvalidArg;
      }
      BydKeyFamily fam = BYD_KEY_NONE;
      if (StrUtil::equalsIgnoreCase(family, "auto")) {
        fam = BYD_KEY_NONE;
      } else if (StrUtil::equalsIgnoreCase(family, "legacy")) {
        fam = BYD_KEY_LEGACY;
      } else if (StrUtil::equalsIgnoreCase(family, "dk")) {
        fam = BYD_KEY_DK;
      } else {
        reason = "invalid_family";
        return BleProtocol::kInvalidArg;
      }
      if (!d_.keys->setFamily(fam)) {
        reason = "nvs_write_failed";
        return BleProtocol::kStorageError;
      }
      audit("key.set_family", handle, "ok");
      appendKeyStatus(w);
      return BleProtocol::kOk;
    }

    case kOpKeyClear:
      d_.keys->clearKeys();
      audit("key.clear", handle, "ok");
      appendKeyStatus(w);
      return BleProtocol::kOk;

    default:
      reason = "unknown_opcode";
      return BleProtocol::kUnsupported;
  }
}

uint8_t RemoteApiService::handleBle(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason,
                                    int64_t now, uint16_t handle)
{
  if (d_.phone == nullptr) {
    reason = "ble_unavailable";
    return BleProtocol::kNotReady;
  }

  switch (opcode) {
    case kOpBleGetStatus:
      appendBleStatus(w, now);
      return BleProtocol::kOk;

    case kOpBlePairStart: {
      uint32_t window = CONSOLE_PHONE_PAIR_WINDOW_DEFAULT_S;
      if (tlv.contains(0x01)) {
        if (!tlv.readU32(0x01, &window) || window < CONSOLE_PHONE_PAIR_WINDOW_MIN_S ||
            window > CONSOLE_PHONE_PAIR_WINDOW_MAX_S) {
          reason = "window_out_of_range";
          return BleProtocol::kInvalidArg;
        }
      }
      const char* why = nullptr;
      if (!d_.phone->openPairingWindow(window, &why)) {
        return mapPairFail(why, reason);
      }
      audit("ble.pair_start", handle, "ok");
      w.addU32(0x01, window);
      w.addString(0x02, d_.phone->pairModeName());
      return BleProtocol::kOk;
    }

    case kOpBlePairStop:
      d_.phone->closePairingWindow();
      audit("ble.pair_stop", handle, "ok");
      w.addString(0x01, d_.phone->pairModeName());
      w.addU8(0x02, static_cast<uint8_t>(d_.phone->bondCount()));
      return BleProtocol::kOk;

    case kOpBleBondList: {
      PhoneBond bonds[CONSOLE_PHONE_MAX_BONDS] = {};
      const size_t count = d_.phone->copyBonds(bonds, CONSOLE_PHONE_MAX_BONDS);
      w.addU8(0x01, static_cast<uint8_t>(count));
      for (size_t i = 0; i < count && i < 3; ++i) {
        uint8_t nested[128] = {};
        TlvWriter nw(nested, sizeof(nested));
        char masked[24] = {};
        uint8_t macBytes[6] = {};
        if (HexUtil::parseMac(bonds[i].addr, macBytes)) {
          HexUtil::formatMacMasked(macBytes, masked, sizeof(masked));
        } else {
          copyText(masked, sizeof(masked), bonds[i].addr);
        }
        nw.addU16(0x01, bonds[i].bondId);
        nw.addString(0x02, masked);
        nw.addU8(0x03, bonds[i].addrType);
        nw.addString(0x04, bonds[i].name);
        nw.addU32(0x05, bonds[i].lastConnectedMs);
        nw.addBool(0x06, bonds[i].connected);
        nw.addBool(0x07, bonds[i].hidReady);
        nw.addBool(0x08, bonds[i].appSession);
        if (nw.ok()) {
          w.addBytes(static_cast<uint8_t>(0x10u + static_cast<uint8_t>(i)), nested, nw.size());
        }
      }
      return BleProtocol::kOk;
    }

    case kOpBleBondRemove: {
      uint16_t bondId = 0;
      if (!tlv.readU16(0x01, &bondId) || bondId == 0) {
        reason = "invalid_bond_id";
        return BleProtocol::kInvalidArg;
      }
      PhoneBond bonds[CONSOLE_PHONE_MAX_BONDS] = {};
      const size_t count = d_.phone->copyBonds(bonds, CONSOLE_PHONE_MAX_BONDS);
      bool found = false;
      bool connected = false;
      for (size_t i = 0; i < count; ++i) {
        if (bonds[i].bondId == bondId) {
          found = true;
          connected = bonds[i].connected;
          break;
        }
      }
      if (!found) {
        reason = "not_found";
        return BleProtocol::kNotFound;
      }
      const char* why = nullptr;
      if (!d_.phone->deleteBondById(bondId, connected, &why)) {
        reason = why != nullptr ? why : "delete_failed";
        if (strcmp(reason, "not_found") == 0) {
          return BleProtocol::kNotFound;
        }
        if (strcmp(reason, "ota_busy") == 0 || strcmp(reason, "confirm_busy") == 0) {
          return BleProtocol::kBusy;
        }
        if (strcmp(reason, "ble_not_started") == 0) {
          return BleProtocol::kNotReady;
        }
        if (strcmp(reason, "delete_failed") == 0) {
          return BleProtocol::kStorageError;
        }
        return BleProtocol::kInternal;
      }
      w.addBool(0x01, true);
      w.addU16(0x02, bondId);
      w.addU8(0x03, static_cast<uint8_t>(d_.phone->bondCount()));
      w.addString(0x04, d_.phone->pairModeName());
      w.addBool(0x05, connected);
      audit("ble.bond_remove", handle, "ok");
      return BleProtocol::kOk;
    }

    default:
      reason = "unknown_opcode";
      return BleProtocol::kUnsupported;
  }
}

uint8_t RemoteApiService::handleAuto(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason,
                                     int64_t now, uint16_t handle)
{
  if (d_.proximity == nullptr || d_.autoConfigs == nullptr) {
    reason = "proximity_unavailable";
    return BleProtocol::kNotReady;
  }

  switch (opcode) {
    case kOpAutoGetConfig:
      appendAutoConfig(w, d_.proximity->config());
      return BleProtocol::kOk;

    case kOpAutoSetConfig: {
      AutoConfig cfg = AutoConfigRepository::defaults();
      bool b = false;
      uint8_t u8 = 0;
      int8_t i8 = 0;
      uint16_t u16 = 0;
      if (!requireBool(tlv, 0x01, &b, &reason, "invalid_auto_unlock")) return BleProtocol::kInvalidArg;
      cfg.auto_unlock = b ? 1 : 0;
      if (!requireBool(tlv, 0x02, &b, &reason, "invalid_auto_lock")) return BleProtocol::kInvalidArg;
      cfg.auto_lock = b ? 1 : 0;
      if (!requireBool(tlv, 0x04, &b, &reason, "invalid_unlock_ac")) return BleProtocol::kInvalidArg;
      cfg.unlock_ac = b ? 1 : 0;
      if (!requireBool(tlv, 0x05, &b, &reason, "invalid_lock_power_off")) return BleProtocol::kInvalidArg;
      cfg.lock_power_off = b ? 1 : 0;
      if (!requireBool(tlv, 0x06, &b, &reason, "invalid_lock_close_windows")) return BleProtocol::kInvalidArg;
      cfg.lock_close_windows = b ? 1 : 0;
      if (!requireU8(tlv, 0x07, &u8, &reason, "invalid_power_cmd")) return BleProtocol::kInvalidArg;
      cfg.power_cmd = u8;
      if (!requireU8(tlv, 0x08, &u8, &reason, "invalid_window_cmd")) return BleProtocol::kInvalidArg;
      cfg.window_cmd = u8;
      if (!requireI8(tlv, 0x09, &i8, &reason, "invalid_near")) return BleProtocol::kInvalidArg;
      cfg.near = i8;
      if (!requireI8(tlv, 0x0A, &i8, &reason, "invalid_far")) return BleProtocol::kInvalidArg;
      cfg.far = i8;
      if (!requireU16(tlv, 0x0B, &u16, &reason, "invalid_cooldown_s")) return BleProtocol::kInvalidArg;
      cfg.cooldown_s = u16;
      if (!requireU16(tlv, 0x0C, &u16, &reason, "invalid_timeout_s")) return BleProtocol::kInvalidArg;
      cfg.timeout_s = u16;
      if (!requireU8(tlv, 0x0D, &u8, &reason, "invalid_near_samples")) return BleProtocol::kInvalidArg;
      cfg.near_samples = u8;
      if (!requireBool(tlv, 0x0E, &b, &reason, "invalid_auto_enabled")) return BleProtocol::kInvalidArg;
      cfg.auto_enabled = b ? 1 : 0;
      if (!requireU8(tlv, 0x0F, &u8, &reason, "invalid_far_samples")) return BleProtocol::kInvalidArg;
      cfg.far_samples = u8;
      if (!requireU16(tlv, 0x10, &u16, &reason, "invalid_lock_step_ms")) return BleProtocol::kInvalidArg;
      cfg.lock_step_ms = u16;
      const char* why = nullptr;
      if (!d_.proximity->applyConfig(cfg, &why)) {
        reason = why != nullptr ? why : "auto_rejected";
        if (strcmp(reason, "no_bonded_phone") == 0) {
          return BleProtocol::kNotReady;
        }
        if (strcmp(reason, "nvs_write_failed") == 0) {
          return BleProtocol::kStorageError;
        }
        return BleProtocol::kInvalidArg;
      }
      audit("auto.set_config", handle, "ok");
      appendAutoConfig(w, d_.proximity->config());
      return BleProtocol::kOk;
    }

    case kOpAutoReset: {
      const char* why = nullptr;
      if (!d_.proximity->applyConfig(AutoConfigRepository::defaults(), &why)) {
        reason = why != nullptr ? why : "auto_rejected";
        if (strcmp(reason, "no_bonded_phone") == 0) {
          return BleProtocol::kNotReady;
        }
        if (strcmp(reason, "nvs_write_failed") == 0) {
          return BleProtocol::kStorageError;
        }
        return BleProtocol::kInvalidArg;
      }
      audit("auto.reset", handle, "ok");
      appendAutoConfig(w, d_.proximity->config());
      return BleProtocol::kOk;
    }

    case kOpAutoGetStatus:
      appendAutoStatus(w, now);
      return BleProtocol::kOk;

    default:
      reason = "unknown_opcode";
      return BleProtocol::kUnsupported;
  }
}

uint8_t RemoteApiService::handleLog(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason)
{
  if (d_.logger == nullptr) {
    reason = "logger_unavailable";
    return BleProtocol::kNotReady;
  }

  switch (opcode) {
    case kOpLogSetLevel: {
      char text[16] = {};
      if (!tlv.readString(0x01, text, sizeof(text))) {
        reason = "invalid_level";
        return BleProtocol::kInvalidArg;
      }
      int level = 0;
      if (!Logger::parseLevel(text, &level)) {
        reason = "invalid_level";
        return BleProtocol::kInvalidArg;
      }
      d_.logger->setLevel(level);
      w.addString(0x01, Logger::levelName(level));
      w.addU8(0x02, static_cast<uint8_t>(level));
      return BleProtocol::kOk;
    }

    case kOpLogStream: {
      bool enabled = false;
      if (!tlv.readBool(0x01, &enabled)) {
        reason = "invalid_enabled";
        return BleProtocol::kInvalidArg;
      }
      uint8_t level = static_cast<uint8_t>(d_.logger->level());
      if (tlv.contains(0x02)) {
        if (!tlv.readU8(0x02, &level) || level > Logger::kDebug) {
          reason = "invalid_level";
          return BleProtocol::kInvalidArg;
        }
      }
      logStreamEnabled_ = enabled;
      logStreamLevel_ = level;
      logThrottleActive_ = false;
      lastLogEventMs_ = 0;
      droppedLogEvents_ = 0;
      w.addBool(0x01, enabled);
      w.addU8(0x02, level);
      w.addString(0x03, Logger::levelName(level));
      return BleProtocol::kOk;
    }

    default:
      reason = "unknown_opcode";
      return BleProtocol::kUnsupported;
  }
}

uint8_t RemoteApiService::handleOta(uint16_t opcode, const TlvReader& tlv, TlvWriter& w, const char*& reason,
                                    uint16_t handle, int64_t now)
{
  if (d_.ota == nullptr || d_.otaGatt == nullptr) {
    reason = "ota_unavailable";
    return BleProtocol::kNotReady;
  }

  switch (opcode) {
    case kOpOtaInfo:
      appendOtaInfo(w);
      return BleProtocol::kOk;

    case kOpOtaStart: {
      uint32_t size = 0;
      if (!requireU32(tlv, 0x01, &size, &reason, "invalid_size")) {
        return BleProtocol::kInvalidArg;
      }
      const uint8_t* sha = nullptr;
      size_t shaLen = 0;
      if (!tlv.readBytes(0x02, &sha, &shaLen) || shaLen != 32 || sha == nullptr) {
        reason = "invalid_sha256";
        return BleProtocol::kInvalidArg;
      }
      uint16_t chunkMax = static_cast<uint16_t>(d_.otaGatt->maxChunkData(handle));
      if (chunkMax == 0) {
        chunkMax = 1;
      }
      // OTA 优先于在途控车/靠近自动化：主动取消并推进一次状态机，
      // 避免控车链路长时间等待车辆响应时永久阻断本地升级。
      if (d_.control != nullptr && d_.control->busy()) {
        d_.control->cancel();
        d_.control->poll();
      }
      const bool controlBusy = d_.control != nullptr && d_.control->busy();
      const bool pairBusy = d_.phone != nullptr && d_.phone->pairingWindowActive();
      const bool pairConfirm = d_.phone != nullptr && d_.phone->confirmationPending();
      const char* why = nullptr;
      const uint8_t status =
          d_.ota->start(handle, size, sha, chunkMax, now, controlBusy, pairBusy, pairConfirm, &why);
      syncOtaBusy();
      if (status != BleProtocol::kOk) {
        reason = why != nullptr ? why : "ota_start_failed";
        return status;
      }
      d_.otaGatt->clearData();
      audit("ota.start", handle, "ok");
      w.addU32(0x01, d_.ota->sessionId());
      w.addU32(0x02, d_.ota->size());
      w.addU16(0x03, d_.ota->chunkMax());
      w.addU32(0x04, d_.ota->window());
      w.addString(0x06, d_.ota->stateName());
      return BleProtocol::kOk;
    }

    case kOpOtaFinish: {
      uint32_t sid = 0;
      if (tlv.contains(0x01) && !tlv.readU32(0x01, &sid)) {
        reason = "invalid_session_id";
        return BleProtocol::kInvalidArg;
      }
      const char* why = nullptr;
      const uint8_t status = d_.ota->finish(handle, sid, now, &why);
      if (status != BleProtocol::kOk) {
        reason = why != nullptr ? why : "ota_finish_failed";
        return status;
      }
      d_.otaGatt->clearData();
      audit("ota.finish", handle, "ok");
      w.addU32(0x01, d_.ota->sessionId());
      w.addBool(0x02, true);
      w.addString(0x03, d_.ota->stateName());
      return BleProtocol::kOk;
    }

    case kOpOtaAbort: {
      uint32_t sid = 0;
      if (tlv.contains(0x01) && !tlv.readU32(0x01, &sid)) {
        reason = "invalid_session_id";
        return BleProtocol::kInvalidArg;
      }
      const char* why = nullptr;
      const uint8_t status = d_.ota->abort(handle, sid, now, &why);
      if (status != BleProtocol::kOk) {
        reason = why != nullptr ? why : "ota_abort_failed";
        return status;
      }
      d_.otaGatt->clearData();
      syncOtaBusy();
      audit("ota.abort", handle, "ok");
      w.addString(0x01, d_.ota->stateName());
      return BleProtocol::kOk;
    }

    case kOpOtaApply: {
      uint32_t sid = 0;
      if (tlv.contains(0x01) && !tlv.readU32(0x01, &sid)) {
        reason = "invalid_session_id";
        return BleProtocol::kInvalidArg;
      }
      const char* why = nullptr;
      const uint8_t status = d_.ota->apply(handle, sid, now, &why);
      if (status != BleProtocol::kOk) {
        reason = why != nullptr ? why : "ota_apply_failed";
        return status;
      }
      audit("ota.apply", handle, "ok");
      w.addString(0x01, d_.ota->stateName());
      w.addU32(0x02, OtaManager::kRebootDelayMs);
      return BleProtocol::kOk;
    }

    default:
      reason = "unknown_opcode";
      return BleProtocol::kUnsupported;
  }
}

// ---------------------------------------------------------------------------
// 事件转发
// ---------------------------------------------------------------------------

void RemoteApiService::onControlEvent(const ControlEvent& event)
{
  if (d_.appGatt == nullptr) {
    return;
  }
  if (event.kind == ControlEvent::KindResult) {
    uint8_t buf[200] = {};
    TlvWriter w(buf, sizeof(buf));
    appendResult(w, true, event.result);
    if (w.ok()) {
      d_.appGatt->queueEvent(kEventControlResult, w.data(), w.size(), false);
    }
    return;
  }
  if (event.kind == ControlEvent::KindLockState) {
    uint8_t buf[128] = {};
    TlvWriter w(buf, sizeof(buf));
    const BydLockStateInfo& l = event.lock;
    w.addString(0x20, lockStateName(l.state));
    w.addBool(0x21, l.valid);
    w.addBool(0x22, l.stable);
    w.addString(0x23, reasonName(l.reason));
    w.addU16(0x24, l.reports);
    w.addU16(0x25, l.ignored);
    w.addU32(0x26, l.elapsed_ms);
    if (w.ok()) {
      d_.appGatt->queueEvent(kEventControlLockState, w.data(), w.size(), false);
    }
  }
}

void RemoteApiService::onPhoneEvent(const PhoneEvent& event)
{
  if (event.kind == PhoneEventKind::Linked && !event.ok) {
    // 连接断开：清理订阅、分片重组与 OTA 会话
    if (d_.appGatt != nullptr) {
      d_.appGatt->onDisconnect(event.handle);
    }
    if (d_.otaGatt != nullptr) {
      d_.otaGatt->onDisconnect(event.handle);
      d_.otaGatt->clearData();
    }
    if (d_.ota != nullptr) {
      d_.ota->onDisconnect(event.handle, static_cast<int64_t>(millis()));
      syncOtaBusy();
    }
    if (reasmApp_.handle == event.handle) {
      reasmApp_.reasm.reset();
    }
    if (reasmOta_.handle == event.handle) {
      reasmOta_.reasm.reset();
    }
  }
  if (d_.appGatt == nullptr) {
    return;
  }

  uint8_t buf[280] = {};
  TlvWriter w(buf, sizeof(buf));
  const char* kind = "unknown";
  const char* state = "unknown";
  switch (event.kind) {
    case PhoneEventKind::Mode:
      kind = "mode";
      state = event.text;
      w.addString(0x0A, event.text);
      w.addU32(0x09, event.value);
      break;
    case PhoneEventKind::PairPrompt:
      kind = "pair_prompt";
      state = "confirm";
      w.addU32(0x06, event.passkey);
      w.addU16(0x07, event.timeoutSec);
      w.addString(0x0C, "click_boot");
      break;
    case PhoneEventKind::PairResult:
      kind = "pair_result";
      state = event.ok ? "paired" : "failed";
      w.addString(0x08, event.text);
      w.addU32(0x09, event.value);
      if (event.addr[0] != '\0') {
        w.addString(0x05, event.addr);
      }
      break;
    case PhoneEventKind::Linked:
      kind = "linked";
      state = event.ok ? "linked" : "unlinked";
      w.addU32(0x0D, event.value);
      if (event.addr[0] != '\0') {
        w.addString(0x05, event.addr);
      }
      if (event.ok && d_.phone != nullptr) {
        const uint16_t bondId = d_.phone->bondIdForAddr(event.addr);
        if (bondId != 0) {
          w.addU16(0x04, bondId);
        }
      }
      break;
    case PhoneEventKind::Auth: {
      kind = "auth";
      state = event.ok ? "auth_ok" : "auth_failed";
      w.addU32(0x09, event.value);
      if (event.addr[0] != '\0') {
        w.addString(0x05, event.addr);
      }
      if (event.ok) {
        if (event.aux != 0) {
          w.addU16(0x04, static_cast<uint16_t>(event.aux));
        }
      } else {
        w.addString(0x08, event.text);
      }
      break;
    }
    case PhoneEventKind::Hid:
      kind = "hid";
      state = event.ok ? "hid_ready" : "hid_lost";
      if (event.value != 0) {
        w.addU16(0x04, static_cast<uint16_t>(event.value));
      }
      if (event.addr[0] != '\0') {
        w.addString(0x05, event.addr);
      }
      w.addBool(0x0B, event.ok);
      break;
    case PhoneEventKind::App:
      kind = "app";
      state = event.ok ? "app_open" : "app_closed";
      if (event.value != 0) {
        w.addU16(0x04, static_cast<uint16_t>(event.value));
      }
      if (event.addr[0] != '\0') {
        w.addString(0x05, event.addr);
      }
      w.addBool(0x0B, event.hidReady);
      break;
    case PhoneEventKind::Error:
    default:
      kind = "error";
      state = "error";
      w.addString(0x08, event.text);
      break;
  }
  w.addString(0x01, kind);
  w.addString(0x02, state);
  w.addBool(0x03, event.ok);
  if (w.ok()) {
    d_.appGatt->queueEvent(kEventPhone, w.data(), w.size(), false);
  }
}

void RemoteApiService::onProximityEvent(const ProximityEvent& event)
{
  if (d_.appGatt == nullptr) {
    return;
  }
  uint8_t buf[320] = {};
  TlvWriter w(buf, sizeof(buf));
  const char* name = "info";
  const char* reasonText = nullptr;
  const char* resultText = nullptr;
  bool includeConfig = false;

  switch (event.kind) {
    case ProximityEventKind::Queued:
      name = "queued";
      break;
    case ProximityEventKind::Result:
      name = event.ok ? "confirmed" : "failed";
      resultText = resultName(static_cast<BydResult>(event.result));
      reasonText = reasonName(static_cast<BydReason>(event.reason));
      break;
    case ProximityEventKind::Retrying:
      name = "retrying";
      reasonText = event.text;
      break;
    case ProximityEventKind::Aborted:
      name = "aborted";
      reasonText = event.text;
      break;
    case ProximityEventKind::SignalLost:
      name = "signal_lost";
      break;
    case ProximityEventKind::Info:
    default:
      if (strcmp(event.text, "config_changed") == 0) {
        name = "config_changed";
        includeConfig = true;
      } else {
        name = "info";
        reasonText = event.text;
      }
      break;
  }

  w.addString(0x20, name);
  if (event.action[0] != '\0') {
    w.addString(0x21, event.action);
  }
  if (resultText != nullptr) {
    w.addString(0x23, resultText);
  }
  if (reasonText != nullptr && reasonText[0] != '\0') {
    w.addString(0x24, reasonText);
  }
  w.addI8(0x25, static_cast<int8_t>(event.rssi));
  w.addBool(0x26, event.signalLoss);
  w.addU8(0x27, event.retries);
  w.addU16(0x28, event.delayMs);
  if (includeConfig && d_.proximity != nullptr) {
    appendAutoConfig(w, d_.proximity->config());
  }
  if (w.ok()) {
    d_.appGatt->queueEvent(kEventAuto, w.data(), w.size(), false);
  }
}

void RemoteApiService::onOtaEvent(const OtaEvent& event)
{
  if (d_.otaGatt == nullptr) {
    return;
  }
  if (event.kind == OtaEventKind::Error || event.kind == OtaEventKind::Aborted ||
      event.kind == OtaEventKind::Done) {
    d_.otaGatt->clearData();
  }
  uint16_t opcode = kOtaEventError;
  switch (event.kind) {
    case OtaEventKind::Started: opcode = kOtaEventStarted; break;
    case OtaEventKind::Progress: opcode = kOtaEventProgress; break;
    case OtaEventKind::Done: opcode = kOtaEventDone; break;
    case OtaEventKind::Error: opcode = kOtaEventError; break;
    case OtaEventKind::Aborted: opcode = kOtaEventAborted; break;
    default: opcode = kOtaEventError; break;
  }
  uint8_t buf[192] = {};
  TlvWriter w(buf, sizeof(buf));
  w.addU32(0x01, event.sessionId);
  w.addU32(0x02, event.size);
  w.addU32(0x03, event.received);
  w.addU32(0x04, event.written);
  if (event.chunkMax != 0) {
    w.addU16(0x06, event.chunkMax);
  }
  if (event.window != 0) {
    w.addU32(0x07, event.window);
  }
  if (event.kind == OtaEventKind::Done) {
    w.addBool(0x08, event.verified != 0);
  }
  if (event.reason[0] != '\0') {
    w.addString(0x09, event.reason);
  }
  if (w.ok()) {
    d_.otaGatt->queueEvent(opcode, w.data(), w.size(), false);
  }
}

// ---------------------------------------------------------------------------
// 日志事件旁路
// ---------------------------------------------------------------------------

void RemoteApiService::handleLogSink(int level, const char* tag, const char* message)
{
  if (!logStreamEnabled_ || d_.appGatt == nullptr) {
    return;
  }
  if (level < static_cast<int>(logStreamLevel_) || level > Logger::kDebug) {
    return;
  }
  const uint32_t now = static_cast<uint32_t>(millis());
  if (logThrottleActive_ && static_cast<uint32_t>(now - lastLogEventMs_) < 50u) {
    ++droppedLogEvents_;
    return;
  }
  uint8_t buf[AppGattService::kEventPayloadMax] = {};
  size_t len = 0;
  if (!encodeLogEvent(static_cast<uint8_t>(level), tag, message, droppedLogEvents_, buf, sizeof(buf), &len)) {
    ++droppedLogEvents_;
    return;
  }
  if (!d_.appGatt->queueEvent(kEventLog, buf, len, true)) {
    ++droppedLogEvents_;
    return;
  }
  lastLogEventMs_ = now;
  logThrottleActive_ = true;
  droppedLogEvents_ = 0;
}

bool RemoteApiService::encodeLogEvent(uint8_t level, const char* tag, const char* message, uint32_t dropped,
                                      uint8_t* out, size_t cap, size_t* outLen) const
{
  if (out == nullptr || outLen == nullptr) {
    return false;
  }
  TlvWriter w(out, cap);
  char msg[160] = {};
  char tagBuf[24] = {};
  copyText(msg, sizeof(msg), message != nullptr ? message : "");
  copyText(tagBuf, sizeof(tagBuf), tag != nullptr ? tag : "app");
  w.addU8(0x01, level);
  w.addString(0x02, Logger::levelName(level));
  w.addString(0x03, tagBuf);
  w.addString(0x04, msg);
  w.addU32(0x05, dropped);
  if (!w.ok()) {
    return false;
  }
  *outLen = w.size();
  return true;
}
