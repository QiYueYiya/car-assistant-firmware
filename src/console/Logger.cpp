#include "Logger.h"

#include <stdio.h>
#include <string.h>

#include "console_config.h"
#include "console/ConsoleIo.h"
#include "util/Str.h"

Logger* Logger::current_ = nullptr;

Logger::Logger(ConsoleIo& io) : io_(io), level_(CONSOLE_LOG_LEVEL)
{
  current_ = this;
}

Logger::~Logger()
{
  if (current_ == this) {
    current_ = nullptr;
  }
}

void Logger::setEventSink(void* ctx, EventSink sink)
{
  sinkCtx_ = ctx;
  sink_ = sink;
}

void Logger::setLevel(int level)
{
  if (level < kError) {
    level = kError;
  }
  if (level > kDebug) {
    level = kDebug;
  }
  level_ = level;
}

void Logger::log(int level, const char* tag, const char* fmt, ...)
{
  va_list args;
  va_start(args, fmt);
  vlog(level, tag, fmt, args);
  va_end(args);
}

void Logger::error(const char* tag, const char* fmt, ...)
{
  va_list args;
  va_start(args, fmt);
  vlog(kError, tag, fmt, args);
  va_end(args);
}

void Logger::warn(const char* tag, const char* fmt, ...)
{
  va_list args;
  va_start(args, fmt);
  vlog(kWarn, tag, fmt, args);
  va_end(args);
}

void Logger::info(const char* tag, const char* fmt, ...)
{
  va_list args;
  va_start(args, fmt);
  vlog(kInfo, tag, fmt, args);
  va_end(args);
}

void Logger::debug(const char* tag, const char* fmt, ...)
{
  va_list args;
  va_start(args, fmt);
  vlog(kDebug, tag, fmt, args);
  va_end(args);
}

void Logger::vlog(int level, const char* tag, const char* fmt, va_list args)
{
  if (level < kError || level > level_) {
    return;
  }
  vsnprintf(msgBuf_, sizeof(msgBuf_), fmt, args);
  char prefix = 'D';
  switch (level) {
    case kError: prefix = 'E'; break;
    case kWarn: prefix = 'W'; break;
    case kInfo: prefix = 'I'; break;
    default: prefix = 'D'; break;
  }
  const char* tagText = tag != nullptr ? tag : "app";
  const int prefixLen = snprintf(prefixBuf_, sizeof(prefixBuf_), "[%c] %s: ", prefix, tagText);
  if (prefixLen > 0) {
    const size_t plen = static_cast<size_t>(prefixLen) >= sizeof(prefixBuf_) ? sizeof(prefixBuf_) - 1u
                                                                             : static_cast<size_t>(prefixLen);
    io_.write(prefixBuf_, plen);
  }
  io_.write(msgBuf_, strlen(msgBuf_));
  io_.write("\r\n", 2);
  if (sink_ != nullptr) {
    sink_(sinkCtx_, level, tagText, msgBuf_);
  }
}

const char* Logger::levelName(int level)
{
  switch (level) {
    case kError: return "error";
    case kWarn: return "warn";
    case kInfo: return "info";
    case kDebug: return "debug";
    default: return "unknown";
  }
}

bool Logger::parseLevel(const char* text, int* out)
{
  if (text == nullptr || out == nullptr) {
    return false;
  }
  if (StrUtil::equalsIgnoreCase(text, "error") || strcmp(text, "0") == 0) {
    *out = kError;
    return true;
  }
  if (StrUtil::equalsIgnoreCase(text, "warn") || strcmp(text, "1") == 0) {
    *out = kWarn;
    return true;
  }
  if (StrUtil::equalsIgnoreCase(text, "info") || strcmp(text, "2") == 0) {
    *out = kInfo;
    return true;
  }
  if (StrUtil::equalsIgnoreCase(text, "debug") || strcmp(text, "3") == 0) {
    *out = kDebug;
    return true;
  }
  return false;
}
