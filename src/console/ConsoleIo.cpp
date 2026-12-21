#include "ConsoleIo.h"

#include <stdio.h>
#include <string.h>

#include <Arduino.h>

#include "console_config.h"
#include "platform/SerialBootstrap.h"

ConsoleIo::PortBuffer& ConsoleIo::bufferOf(PortBuffer* buffers, ConsolePortId port)
{
  return buffers[static_cast<uint8_t>(port)];
}

bool ConsoleIo::portEnabled(ConsolePortId port) const
{
  if (port == ConsolePortId::Usb) {
    return true;
  }
  if (port == ConsolePortId::Uart0) {
#if CONSOLE_DUAL_PORT
    return true;
#else
    return false;
#endif
  }
  return false;
}

const char* ConsoleIo::portName(ConsolePortId port)
{
  switch (port) {
    case ConsolePortId::Usb: return "usb";
    case ConsolePortId::Uart0: return "uart0";
    default: return "none";
  }
}

void ConsoleIo::begin()
{
  if (started_) {
    return;
  }
  SerialBootstrap::begin();
  // USB CDC 无主机读取时不阻塞主循环，写满后直接丢弃
  Serial.setTxTimeoutMs(0);
  started_ = true;
}

void ConsoleIo::setLineHandler(LineHandler handler, void* ctx)
{
  handler_ = handler;
  handlerCtx_ = ctx;
}

int ConsoleIo::readByte(ConsolePortId port)
{
  if (port == ConsolePortId::Usb) {
    return Serial.read();
  }
#if CONSOLE_DUAL_PORT
  if (port == ConsolePortId::Uart0) {
    return Serial0.read();
  }
#endif
  return -1;
}

void ConsoleIo::writeToPort(ConsolePortId port, const char* data, size_t len)
{
  if (data == nullptr || len == 0) {
    return;
  }
  if (port == ConsolePortId::Usb) {
    Serial.write(reinterpret_cast<const uint8_t*>(data), len);
  }
#if CONSOLE_DUAL_PORT
  else if (port == ConsolePortId::Uart0) {
    Serial0.write(reinterpret_cast<const uint8_t*>(data), len);
  }
#endif
}

void ConsoleIo::write(const char* data, size_t len)
{
  if (!started_ || data == nullptr || len == 0) {
    return;
  }
  if (active_ != ConsolePortId::None) {
    writeToPort(active_, data, len);
    return;
  }
  // 会话锁定前把输出广播给所有已启用端口
  if (portEnabled(ConsolePortId::Usb)) {
    writeToPort(ConsolePortId::Usb, data, len);
  }
  if (portEnabled(ConsolePortId::Uart0)) {
    writeToPort(ConsolePortId::Uart0, data, len);
  }
}

void ConsoleIo::print(const char* text)
{
  if (text == nullptr) {
    return;
  }
  write(text, strlen(text));
}

void ConsoleIo::printf(const char* fmt, ...)
{
  va_list args;
  va_start(args, fmt);
  const int written = vsnprintf(printfBuf_, sizeof(printfBuf_), fmt, args);
  va_end(args);
  if (written <= 0) {
    return;
  }
  const size_t len = (static_cast<size_t>(written) >= sizeof(printfBuf_)) ? (sizeof(printfBuf_) - 1u)
                                                                          : static_cast<size_t>(written);
  write(printfBuf_, len);
}

bool ConsoleIo::hasInput()
{
  if (!started_) {
    return false;
  }
  for (uint8_t i = 1; i <= 2; ++i) {
    const ConsolePortId port = static_cast<ConsolePortId>(i);
    if (!portEnabled(port)) {
      continue;
    }
    if (active_ != ConsolePortId::None && port != active_) {
      continue;
    }
    if (port == ConsolePortId::Usb && Serial.available() > 0) {
      return true;
    }
#if CONSOLE_DUAL_PORT
    if (port == ConsolePortId::Uart0 && Serial0.available() > 0) {
      return true;
    }
#endif
  }
  return false;
}

void ConsoleIo::flush()
{
  if (!started_) {
    return;
  }
  if (active_ == ConsolePortId::Usb) {
    Serial.flush();
  }
#if CONSOLE_DUAL_PORT
  else if (active_ == ConsolePortId::Uart0) {
    Serial0.flush();
  }
#endif
}

void ConsoleIo::poll()
{
  if (!started_) {
    return;
  }
  for (uint8_t i = 1; i <= 2; ++i) {
    const ConsolePortId port = static_cast<ConsolePortId>(i);
    if (!portEnabled(port)) {
      continue;
    }
    for (;;) {
      const int c = readByte(port);
      if (c < 0) {
        break;
      }
      if (active_ != ConsolePortId::None && port != active_) {
        // 非会话端口：静默丢弃输入
        continue;
      }
      feedByte(port, static_cast<uint8_t>(c));
    }
  }
}

void ConsoleIo::feedByte(ConsolePortId port, uint8_t c)
{
  PortBuffer& buf = bufferOf(buffers_, port);

  if (c == '\r' || c == '\n') {
    if (buf.len > 0 || buf.overflow) {
      finishLine(port);
    }
    return;
  }

  if (c == 0x08 || c == 0x7F) {
    if (buf.len > 0) {
      --buf.len;
      if (active_ == port) {
        writeToPort(port, "\b \b", 3);
      }
    }
    return;
  }

  if (c < 0x20 || c > 0x7E) {
    return;
  }

  if (buf.len < CONSOLE_LINE_CAPACITY - 1u) {
    const char ch = static_cast<char>(c);
    buf.line[buf.len++] = ch;
    if (active_ == port) {
      writeToPort(port, &ch, 1);
    }
  } else {
    buf.overflow = true;
  }
}

void ConsoleIo::finishLine(ConsolePortId port)
{
  PortBuffer& buf = bufferOf(buffers_, port);
  char line[CONSOLE_LINE_CAPACITY];
  const size_t len = buf.len;
  const bool overflow = buf.overflow;

  if (len > 0) {
    memcpy(line, buf.line, len);
  }
  line[len] = '\0';
  buf.len = 0;
  buf.overflow = false;

  if (active_ == ConsolePortId::None) {
    active_ = port;
  }
  writeToPort(port, "\r\n", 2);

  if (overflow) {
    static const char kTooLong[] = "ERR line_too_long\r\n";
    writeToPort(port, kTooLong, sizeof(kTooLong) - 1u);
    return;
  }

  if (handler_ != nullptr) {
    handler_(line, handlerCtx_);
  }
}
