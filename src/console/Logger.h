#pragma once

#include <stdarg.h>

class ConsoleIo;

class Logger {
public:
  enum Level {
    kError = 0,
    kWarn = 1,
    kInfo = 2,
    kDebug = 3,
  };

  explicit Logger(ConsoleIo& io);
  ~Logger();

  void setLevel(int level);
  int level() const { return level_; }

  // 日志事件旁路（供 APP 日志事件使用）：对通过当前级别过滤的日志调用，
  // 回调运行在调用日志的同一任务，不得阻塞或递归打日志。
  using EventSink = void (*)(void* ctx, int level, const char* tag, const char* message);
  void setEventSink(void* ctx, EventSink sink);
  static Logger* instance() { return current_; }

  void log(int level, const char* tag, const char* fmt, ...) __attribute__((format(printf, 4, 5)));
  void error(const char* tag, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
  void warn(const char* tag, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
  void info(const char* tag, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
  void debug(const char* tag, const char* fmt, ...) __attribute__((format(printf, 3, 4)));

  static const char* levelName(int level);
  static bool parseLevel(const char* text, int* out);

private:
  void vlog(int level, const char* tag, const char* fmt, va_list args);

  static Logger* current_;

  ConsoleIo& io_;
  int level_;
  void* sinkCtx_ = nullptr;
  EventSink sink_ = nullptr;
  // 成员缓冲降低主循环栈占用；日志不递归，单实例串行使用
  char msgBuf_[224] = {};
  char prefixBuf_[48] = {};
};
