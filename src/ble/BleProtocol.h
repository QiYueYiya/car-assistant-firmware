#pragma once

#include <stddef.h>
#include <stdint.h>

// 蓝牙 APP 应用层协议（纯 C++，可在主机端测试）：
// - 帧：10 字节固定头 + 负载 + CRC16（覆盖头至负载末尾）
// - 负载：TLV 序列（tag 1 字节 + len 2 字节小端 + value）
// - 超过单帧负载上限的消息按 FIRST/LAST 标志分片，总消息上限 2048 字节
namespace BleProtocol {

constexpr uint8_t kVersion = 1;
constexpr size_t kHeaderSize = 10;
constexpr size_t kCrcSize = 2;
constexpr size_t kFrameOverhead = kHeaderSize + kCrcSize;
constexpr size_t kMaxMessage = 2048;
constexpr size_t kMaxFramePayload = 500;  // 512 字节 GATT 属性上限 - 10 字节头 - 2 字节 CRC
constexpr size_t kMaxTlvFields = 32;
constexpr uint8_t kTagReason = 0xFE;  // 响应公共字段：稳定错误原因字符串
constexpr uint8_t kTagDetail = 0xFF;  // 响应公共字段：补充说明字符串

enum FrameType : uint8_t {
  kTypeRequest = 1,
  kTypeResponse = 2,
  kTypeEvent = 3,
};

enum FrameFlags : uint8_t {
  kFlagFirst = 0x01,
  kFlagLast = 0x02,
};

enum Status : uint8_t {
  kOk = 0,
  kInvalidArg = 1,
  kUnauthorized = 2,
  kNotReady = 3,
  kBusy = 4,
  kUnsupported = 5,
  kNotFound = 6,
  kStorageError = 7,
  kInternal = 8,
};

struct FrameView {
  uint8_t version = 0;
  uint8_t type = 0;
  uint8_t flags = 0;
  uint8_t status = 0;
  uint16_t seq = 0;
  uint16_t opcode = 0;
  uint16_t payloadLen = 0;
  const uint8_t* payload = nullptr;
};

// CRC-16/CCITT-FALSE（多项式 0x1021，初值 0xFFFF），帧尾小端存储。
uint16_t crc16(const uint8_t* data, size_t len);

// 编码一帧；容量不足或负载超长返回 0。
size_t encodeFrame(uint8_t* out, size_t cap, uint8_t type, uint8_t flags, uint8_t status, uint16_t seq,
                   uint16_t opcode, const uint8_t* payload, size_t payloadLen);

// 解码并校验版本、长度与 CRC16；失败返回 false。
bool decodeFrame(const uint8_t* data, size_t len, FrameView* out);

// 将完整消息按 maxPayload（每帧负载上限）切分并逐帧回调写出。
// write 回调返回 false 时停止并返回 false。
using FrameWriteFn = bool (*)(void* ctx, const uint8_t* frame, size_t len);
bool writeMessage(FrameWriteFn write, void* ctx, uint8_t type, uint8_t status, uint16_t seq, uint16_t opcode,
                  const uint8_t* payload, size_t payloadLen, size_t maxPayload);

// TLV 读取器：解析时校验截断、重复 tag 与字段数；未知 tag 跳过。
class TlvReader {
public:
  bool parse(const uint8_t* data, size_t len, const char** why = nullptr);

  size_t count() const { return count_; }
  bool contains(uint8_t tag) const;
  bool find(uint8_t tag, const uint8_t** value, size_t* len) const;

  bool readU8(uint8_t tag, uint8_t* out) const;
  bool readI8(uint8_t tag, int8_t* out) const;
  bool readBool(uint8_t tag, bool* out) const;
  bool readU16(uint8_t tag, uint16_t* out) const;
  bool readU32(uint8_t tag, uint32_t* out) const;
  bool readI32(uint8_t tag, int32_t* out) const;
  // 字符串必须无内嵌 NUL，长度 < cap（复制后补 NUL）。
  bool readString(uint8_t tag, char* out, size_t cap) const;
  bool readBytes(uint8_t tag, const uint8_t** out, size_t* len) const;

private:
  struct Field {
    uint8_t tag = 0;
    uint16_t len = 0;
    const uint8_t* value = nullptr;
  };
  Field fields_[kMaxTlvFields] = {};
  size_t count_ = 0;
};

// TLV 写入器：容量固定，溢出后 ok() 为 false。
class TlvWriter {
public:
  TlvWriter(uint8_t* buf, size_t cap) : buf_(buf), cap_(cap) {}

  void reset() { len_ = 0; overflow_ = false; }
  bool ok() const { return !overflow_; }
  const uint8_t* data() const { return buf_; }
  size_t size() const { return len_; }

  bool addU8(uint8_t tag, uint8_t value);
  bool addI8(uint8_t tag, int8_t value);
  bool addBool(uint8_t tag, bool value) { return addU8(tag, value ? 1 : 0); }
  bool addU16(uint8_t tag, uint16_t value);
  bool addU32(uint8_t tag, uint32_t value);
  bool addI32(uint8_t tag, int32_t value);
  bool addBytes(uint8_t tag, const uint8_t* data, size_t len);
  bool addString(uint8_t tag, const char* text);

private:
  bool addHeader(uint8_t tag, size_t len);

  uint8_t* buf_ = nullptr;
  size_t cap_ = 0;
  size_t len_ = 0;
  bool overflow_ = false;
};

// 请求分片重组器：每个连接/通道一个实例。
class Reassembler {
public:
  enum Result : uint8_t {
    kNone = 0,
    kComplete = 1,
    kError = 2,
  };

  void reset();

  // 喂入一帧请求；Complete 时通过 data()/size()/seq()/opcode() 读取完整消息。
  // Error 时 why 指向静态原因字符串，outStatus 为建议响应状态码。
  Result feed(const FrameView& frame, const char** why = nullptr, uint8_t* outStatus = nullptr);

  bool active() const { return active_; }
  uint16_t seq() const { return seq_; }
  uint16_t opcode() const { return opcode_; }
  const uint8_t* data() const { return buffer_; }
  size_t size() const { return len_; }

private:
  bool active_ = false;
  uint16_t seq_ = 0;
  uint16_t opcode_ = 0;
  size_t len_ = 0;
  uint8_t buffer_[kMaxMessage] = {};
};

}  // namespace BleProtocol
