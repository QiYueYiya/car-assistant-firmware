#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"

enum class ConsolePortId : uint8_t {
  None = 0,
  Usb = 1,
  Uart0 = 2,
};

// 行式控制台：管理 USB Serial/JTAG 与 UART0 输入输出。
// 同一时间只允许一个端口成为会话端口：首次收到完整一行的端口被锁定，
// 之后其它端口的输入静默丢弃，所有输出只发往会话端口。
class ConsoleIo {
public:
  using LineHandler = void (*)(const char* line, void* ctx);

  void begin();
  void setLineHandler(LineHandler handler, void* ctx);
  void poll();
  bool hasInput();

  void write(const char* data, size_t len);
  void print(const char* text);
  void printf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
  void flush();

  ConsolePortId activePort() const { return active_; }
  static const char* portName(ConsolePortId port);

private:
  struct PortBuffer {
    char line[CONSOLE_LINE_CAPACITY];
    uint16_t len = 0;
    bool overflow = false;
  };

  bool portEnabled(ConsolePortId port) const;
  int readByte(ConsolePortId port);
  void writeToPort(ConsolePortId port, const char* data, size_t len);
  void feedByte(ConsolePortId port, uint8_t c);
  void finishLine(ConsolePortId port);
  static PortBuffer& bufferOf(PortBuffer* buffers, ConsolePortId port);

  LineHandler handler_ = nullptr;
  void* handlerCtx_ = nullptr;
  ConsolePortId active_ = ConsolePortId::None;
  PortBuffer buffers_[3];
  bool started_ = false;
  char printfBuf_[512] = {};
};
