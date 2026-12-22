#pragma once

#include <stddef.h>
#include <stdint.h>

#include <BydControl.h>
#include <port/BydEsp32BleLink.h>

#include "app_config.h"

// poll() 回调内产生的异步事件，由应用循环在 poll() 返回后统一输出
struct ControlEvent {
  enum Kind : uint8_t {
    KindResult = 0,
    KindLockState = 1,
    KindProgress = 2,
  };
  uint8_t kind = KindResult;
  BydResultInfo result = {};
  BydLockStateInfo lock = {};
  BydProgress progress = {};
};

// 唯一持有 BydEsp32BleLink 与 BydControl 的封装：
// 所有库调用都必须在同一任务（Arduino loop）中执行。
class ControlService {
public:
  ControlService();
  ~ControlService();
  ControlService(const ControlService&) = delete;
  ControlService& operator=(const ControlService&) = delete;

  BydControl& byd() { return byd_; }

  bool start();
  void poll();
  bool started() const { return begun_; }
  BydState state() const;
  bool busy() const;

  BydAccept unlock(const BydUnlockOptions& opt);
  BydAccept lock(const BydLockOptions& opt);
  BydAccept acOn();
  BydAccept openTrunk();
  BydAccept powerOff();
  BydAccept closeWindows();
  BydAccept requestLockState(uint32_t timeout_ms);
  void cancel();

  bool takeEvent(ControlEvent* out);
  bool hasLastResult() const { return hasResult_; }
  const BydResultInfo& lastResult() const { return lastResult_; }
  uint32_t resultSeq() const { return resultSeq_; }
  uint32_t droppedEvents() const { return droppedEvents_; }

private:
  static void onResultThunk(const BydResultInfo& info, void* ctx);
  static void onLockStateThunk(const BydLockStateInfo& info, void* ctx);
  static void onProgressThunk(const BydProgress& progress, void* ctx);
  void pushEvent(const ControlEvent& event);

  BydEsp32BleLink link_;
  BydControl byd_;
  bool begun_ = false;

  ControlEvent events_[CONSOLE_EVENT_QUEUE_DEPTH] = {};
  uint8_t head_ = 0;
  uint8_t tail_ = 0;
  uint8_t count_ = 0;
  uint32_t droppedEvents_ = 0;

  bool hasResult_ = false;
  BydResultInfo lastResult_ = {};
  uint32_t resultSeq_ = 0;
};
