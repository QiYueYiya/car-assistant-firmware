#include "BleProtocol.h"

#include <string.h>

namespace BleProtocol {

namespace {

void putU16Le(uint8_t* out, uint16_t value)
{
  out[0] = static_cast<uint8_t>(value & 0xFFu);
  out[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

uint16_t getU16Le(const uint8_t* in)
{
  return static_cast<uint16_t>(in[0]) | static_cast<uint16_t>(static_cast<uint16_t>(in[1]) << 8);
}

void putU32Le(uint8_t* out, uint32_t value)
{
  out[0] = static_cast<uint8_t>(value & 0xFFu);
  out[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  out[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
  out[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

uint32_t getU32Le(const uint8_t* in)
{
  return static_cast<uint32_t>(in[0]) | (static_cast<uint32_t>(in[1]) << 8) |
         (static_cast<uint32_t>(in[2]) << 16) | (static_cast<uint32_t>(in[3]) << 24);
}

}  // namespace

uint16_t crc16(const uint8_t* data, size_t len)
{
  uint16_t crc = 0xFFFFu;
  if (data == nullptr) {
    return crc;
  }
  for (size_t i = 0; i < len; ++i) {
    crc ^= static_cast<uint16_t>(data[i]) << 8;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 0x8000u) ? static_cast<uint16_t>((crc << 1) ^ 0x1021u) : static_cast<uint16_t>(crc << 1);
    }
  }
  return crc;
}

size_t encodeFrame(uint8_t* out, size_t cap, uint8_t type, uint8_t flags, uint8_t status, uint16_t seq,
                   uint16_t opcode, const uint8_t* payload, size_t payloadLen)
{
  if (out == nullptr || payloadLen > 0xFFFFu || cap < kFrameOverhead + payloadLen) {
    return 0;
  }
  if (payloadLen > 0 && payload == nullptr) {
    return 0;
  }
  out[0] = kVersion;
  out[1] = type;
  out[2] = flags;
  out[3] = status;
  putU16Le(out + 4, seq);
  putU16Le(out + 6, opcode);
  putU16Le(out + 8, static_cast<uint16_t>(payloadLen));
  if (payloadLen > 0) {
    memcpy(out + kHeaderSize, payload, payloadLen);
  }
  const size_t crcOffset = kHeaderSize + payloadLen;
  putU16Le(out + crcOffset, crc16(out, crcOffset));
  return crcOffset + kCrcSize;
}

bool decodeFrame(const uint8_t* data, size_t len, FrameView* out)
{
  if (data == nullptr || out == nullptr || len < kFrameOverhead) {
    return false;
  }
  if (data[0] != kVersion) {
    return false;
  }
  const uint16_t payloadLen = getU16Le(data + 8);
  if (len != kFrameOverhead + static_cast<size_t>(payloadLen)) {
    return false;
  }
  const size_t crcOffset = kHeaderSize + payloadLen;
  const uint16_t expected = crc16(data, crcOffset);
  if (getU16Le(data + crcOffset) != expected) {
    return false;
  }
  FrameView view;
  view.version = data[0];
  view.type = data[1];
  view.flags = data[2];
  view.status = data[3];
  view.seq = getU16Le(data + 4);
  view.opcode = getU16Le(data + 6);
  view.payloadLen = payloadLen;
  view.payload = payloadLen > 0 ? data + kHeaderSize : nullptr;
  *out = view;
  return true;
}

bool writeMessage(FrameWriteFn write, void* ctx, uint8_t type, uint8_t status, uint16_t seq, uint16_t opcode,
                  const uint8_t* payload, size_t payloadLen, size_t maxPayload)
{
  if (write == nullptr) {
    return false;
  }
  if (payloadLen > kMaxMessage || (payloadLen > 0 && payload == nullptr)) {
    return false;
  }
  if (maxPayload == 0 || maxPayload > kMaxFramePayload) {
    maxPayload = kMaxFramePayload;
  }
  if (payloadLen == 0) {
    uint8_t frame[kFrameOverhead] = {};
    const size_t n = encodeFrame(frame, sizeof(frame), type, kFlagFirst | kFlagLast, status, seq, opcode, nullptr, 0);
    return n > 0 && write(ctx, frame, n);
  }
  size_t offset = 0;
  while (offset < payloadLen) {
    const size_t remaining = payloadLen - offset;
    const size_t chunk = remaining > maxPayload ? maxPayload : remaining;
    const uint8_t flags = static_cast<uint8_t>((offset == 0 ? kFlagFirst : 0) |
                                              (offset + chunk == payloadLen ? kFlagLast : 0));
    uint8_t frame[kFrameOverhead + kMaxFramePayload] = {};
    const size_t n = encodeFrame(frame, sizeof(frame), type, flags, status, seq, opcode, payload + offset, chunk);
    if (n == 0 || !write(ctx, frame, n)) {
      return false;
    }
    offset += chunk;
  }
  return true;
}

bool TlvReader::parse(const uint8_t* data, size_t len, const char** why)
{
  count_ = 0;
  if (why != nullptr) {
    *why = nullptr;
  }
  if (len > 0 && data == nullptr) {
    if (why != nullptr) *why = "null_payload";
    return false;
  }
  size_t pos = 0;
  while (pos < len) {
    if (len - pos < 3) {
      if (why != nullptr) *why = "truncated_tlv";
      return false;
    }
    const uint8_t tag = data[pos];
    const uint16_t vlen = getU16Le(data + pos + 1);
    pos += 3;
    if (static_cast<size_t>(vlen) > len - pos) {
      if (why != nullptr) *why = "truncated_tlv";
      return false;
    }
    for (size_t i = 0; i < count_; ++i) {
      if (fields_[i].tag == tag) {
        if (why != nullptr) *why = "duplicate_tag";
        return false;
      }
    }
    if (count_ >= kMaxTlvFields) {
      if (why != nullptr) *why = "too_many_fields";
      return false;
    }
    fields_[count_].tag = tag;
    fields_[count_].len = vlen;
    fields_[count_].value = vlen > 0 ? data + pos : nullptr;
    ++count_;
    pos += vlen;
  }
  return true;
}

bool TlvReader::contains(uint8_t tag) const
{
  const uint8_t* value = nullptr;
  size_t len = 0;
  return find(tag, &value, &len);
}

bool TlvReader::find(uint8_t tag, const uint8_t** value, size_t* len) const
{
  for (size_t i = 0; i < count_; ++i) {
    if (fields_[i].tag == tag) {
      if (value != nullptr) {
        *value = fields_[i].value;
      }
      if (len != nullptr) {
        *len = fields_[i].len;
      }
      return true;
    }
  }
  return false;
}

bool TlvReader::readU8(uint8_t tag, uint8_t* out) const
{
  const uint8_t* value = nullptr;
  size_t len = 0;
  if (!find(tag, &value, &len) || len != 1 || value == nullptr) {
    return false;
  }
  *out = value[0];
  return true;
}

bool TlvReader::readI8(uint8_t tag, int8_t* out) const
{
  uint8_t raw = 0;
  if (!readU8(tag, &raw)) {
    return false;
  }
  *out = static_cast<int8_t>(raw);
  return true;
}

bool TlvReader::readBool(uint8_t tag, bool* out) const
{
  uint8_t raw = 0;
  if (!readU8(tag, &raw) || raw > 1) {
    return false;
  }
  *out = raw != 0;
  return true;
}

bool TlvReader::readU16(uint8_t tag, uint16_t* out) const
{
  const uint8_t* value = nullptr;
  size_t len = 0;
  if (!find(tag, &value, &len) || len != 2 || value == nullptr) {
    return false;
  }
  *out = getU16Le(value);
  return true;
}

bool TlvReader::readU32(uint8_t tag, uint32_t* out) const
{
  const uint8_t* value = nullptr;
  size_t len = 0;
  if (!find(tag, &value, &len) || len != 4 || value == nullptr) {
    return false;
  }
  *out = getU32Le(value);
  return true;
}

bool TlvReader::readI32(uint8_t tag, int32_t* out) const
{
  uint32_t raw = 0;
  if (!readU32(tag, &raw)) {
    return false;
  }
  *out = static_cast<int32_t>(raw);
  return true;
}

bool TlvReader::readString(uint8_t tag, char* out, size_t cap) const
{
  const uint8_t* value = nullptr;
  size_t len = 0;
  if (out == nullptr || cap == 0 || !find(tag, &value, &len) || len >= cap) {
    return false;
  }
  if (len > 0 && value == nullptr) {
    return false;
  }
  for (size_t i = 0; i < len; ++i) {
    if (value[i] == 0) {
      return false;
    }
  }
  if (len > 0) {
    memcpy(out, value, len);
  }
  out[len] = '\0';
  return true;
}

bool TlvReader::readBytes(uint8_t tag, const uint8_t** out, size_t* len) const
{
  const uint8_t* value = nullptr;
  size_t vlen = 0;
  if (out == nullptr || len == nullptr || !find(tag, &value, &vlen)) {
    return false;
  }
  *out = value;
  *len = vlen;
  return true;
}

bool TlvWriter::addHeader(uint8_t tag, size_t len)
{
  if (overflow_ || len > 0xFFFFu || cap_ - len_ < 3 || cap_ - len_ - 3 < len) {
    overflow_ = true;
    return false;
  }
  buf_[len_] = tag;
  putU16Le(buf_ + len_ + 1, static_cast<uint16_t>(len));
  len_ += 3;
  return true;
}

bool TlvWriter::addU8(uint8_t tag, uint8_t value)
{
  if (!addHeader(tag, 1)) {
    return false;
  }
  buf_[len_++] = value;
  return true;
}

bool TlvWriter::addI8(uint8_t tag, int8_t value)
{
  return addU8(tag, static_cast<uint8_t>(value));
}

bool TlvWriter::addU16(uint8_t tag, uint16_t value)
{
  if (!addHeader(tag, 2)) {
    return false;
  }
  putU16Le(buf_ + len_, value);
  len_ += 2;
  return true;
}

bool TlvWriter::addU32(uint8_t tag, uint32_t value)
{
  if (!addHeader(tag, 4)) {
    return false;
  }
  putU32Le(buf_ + len_, value);
  len_ += 4;
  return true;
}

bool TlvWriter::addI32(uint8_t tag, int32_t value)
{
  return addU32(tag, static_cast<uint32_t>(value));
}

bool TlvWriter::addBytes(uint8_t tag, const uint8_t* data, size_t len)
{
  if (len > 0 && data == nullptr) {
    overflow_ = true;
    return false;
  }
  if (!addHeader(tag, len)) {
    return false;
  }
  if (len > 0) {
    memcpy(buf_ + len_, data, len);
    len_ += len;
  }
  return true;
}

bool TlvWriter::addString(uint8_t tag, const char* text)
{
  if (text == nullptr) {
    text = "";
  }
  return addBytes(tag, reinterpret_cast<const uint8_t*>(text), strlen(text));
}

void Reassembler::reset()
{
  active_ = false;
  seq_ = 0;
  opcode_ = 0;
  len_ = 0;
}

Reassembler::Result Reassembler::feed(const FrameView& frame, const char** why, uint8_t* outStatus)
{
  auto setError = [&](const char* reason, uint8_t status) {
    if (why != nullptr) *why = reason;
    if (outStatus != nullptr) *outStatus = status;
    active_ = false;
    len_ = 0;
    return kError;
  };

  if (why != nullptr) *why = nullptr;
  if (outStatus != nullptr) *outStatus = kOk;

  if (!active_) {
    if ((frame.flags & kFlagFirst) == 0) {
      return setError("missing_first", kInvalidArg);
    }
    if (frame.payloadLen > kMaxMessage) {
      return setError("message_too_large", kInvalidArg);
    }
    seq_ = frame.seq;
    opcode_ = frame.opcode;
    len_ = frame.payloadLen;
    if (len_ > 0) {
      if (frame.payload == nullptr) {
        return setError("null_payload", kInvalidArg);
      }
      memcpy(buffer_, frame.payload, len_);
    }
    active_ = true;
    if ((frame.flags & kFlagLast) != 0) {
      active_ = false;
      return kComplete;
    }
    return kNone;
  }

  if ((frame.flags & kFlagFirst) != 0) {
    return setError("unexpected_first", kInvalidArg);
  }
  if (frame.seq != seq_ || frame.opcode != opcode_) {
    return setError("fragment_mismatch", kInvalidArg);
  }
  if (len_ + frame.payloadLen > kMaxMessage) {
    return setError("message_too_large", kInvalidArg);
  }
  if (frame.payloadLen > 0) {
    if (frame.payload == nullptr) {
      return setError("null_payload", kInvalidArg);
    }
    memcpy(buffer_ + len_, frame.payload, frame.payloadLen);
    len_ += frame.payloadLen;
  }
  if ((frame.flags & kFlagLast) != 0) {
    active_ = false;
    return kComplete;
  }
  return kNone;
}

}  // namespace BleProtocol
