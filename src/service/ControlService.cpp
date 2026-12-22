#include "ControlService.h"

ControlService::ControlService() : link_(), byd_(link_) {}

ControlService::~ControlService() = default;

bool ControlService::start()
{
  if (begun_) {
    return true;
  }
  BydCallbacks callbacks;
  callbacks.ctx = this;
  callbacks.onResult = onResultThunk;
  callbacks.onLockState = onLockStateThunk;
  callbacks.onProgress = onProgressThunk;
  begun_ = byd_.begin(callbacks);
  return begun_;
}

void ControlService::poll()
{
  if (begun_) {
    byd_.poll();
  }
}

BydState ControlService::state() const
{
  return begun_ ? byd_.state() : BYD_STATE_IDLE;
}

bool ControlService::busy() const
{
  return begun_ ? byd_.busy() : false;
}

BydAccept ControlService::unlock(const BydUnlockOptions& opt)
{
  return begun_ ? byd_.unlock(opt) : BYD_ACCEPT_NOT_CONFIGURED;
}

BydAccept ControlService::lock(const BydLockOptions& opt)
{
  return begun_ ? byd_.lock(opt) : BYD_ACCEPT_NOT_CONFIGURED;
}

BydAccept ControlService::acOn()
{
  return begun_ ? byd_.acOn() : BYD_ACCEPT_NOT_CONFIGURED;
}

BydAccept ControlService::openTrunk()
{
  return begun_ ? byd_.openTrunk() : BYD_ACCEPT_NOT_CONFIGURED;
}

BydAccept ControlService::powerOff()
{
  return begun_ ? byd_.powerOff() : BYD_ACCEPT_NOT_CONFIGURED;
}

BydAccept ControlService::closeWindows()
{
  return begun_ ? byd_.closeWindows() : BYD_ACCEPT_NOT_CONFIGURED;
}

BydAccept ControlService::requestLockState(uint32_t timeout_ms)
{
  return begun_ ? byd_.requestLockState(timeout_ms) : BYD_ACCEPT_NOT_CONFIGURED;
}

void ControlService::cancel()
{
  if (begun_) {
    byd_.cancel();
  }
}

bool ControlService::takeEvent(ControlEvent* out)
{
  if (out == nullptr || count_ == 0) {
    return false;
  }
  *out = events_[head_];
  head_ = static_cast<uint8_t>((head_ + 1u) % CONSOLE_EVENT_QUEUE_DEPTH);
  --count_;
  return true;
}

void ControlService::pushEvent(const ControlEvent& event)
{
  if (count_ >= CONSOLE_EVENT_QUEUE_DEPTH) {
    ++droppedEvents_;
    return;
  }
  events_[tail_] = event;
  tail_ = static_cast<uint8_t>((tail_ + 1u) % CONSOLE_EVENT_QUEUE_DEPTH);
  ++count_;
}

void ControlService::onResultThunk(const BydResultInfo& info, void* ctx)
{
  auto* self = static_cast<ControlService*>(ctx);
  self->lastResult_ = info;
  self->hasResult_ = true;
  ++self->resultSeq_;
  ControlEvent event;
  event.kind = ControlEvent::KindResult;
  event.result = info;
  self->pushEvent(event);
}

void ControlService::onLockStateThunk(const BydLockStateInfo& info, void* ctx)
{
  auto* self = static_cast<ControlService*>(ctx);
  ControlEvent event;
  event.kind = ControlEvent::KindLockState;
  event.lock = info;
  self->pushEvent(event);
}

void ControlService::onProgressThunk(const BydProgress& progress, void* ctx)
{
  auto* self = static_cast<ControlService*>(ctx);
  ControlEvent event;
  event.kind = ControlEvent::KindProgress;
  event.progress = progress;
  self->pushEvent(event);
}
