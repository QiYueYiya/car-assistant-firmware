#include "ProximityService.h"

#include <stdio.h>
#include <string.h>

#include <esp_timer.h>

#include "ble/BoundPhoneScanner.h"
#include "ble/PhoneLink.h"
#include "service/ControlService.h"
#include "storage/AutoConfigRepository.h"
#include "util/Names.h"

namespace {

int64_t nowMs()
{
  return esp_timer_get_time() / 1000;
}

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

const char* actionName(ProximityZone zone)
{
  return zone == ProximityZone::Near ? "unlock" : "lock";
}

}  // namespace

ProximityService::ProximityService(PhoneLink& phone, ControlService& control, AutoConfigRepository& configs,
                                   BoundPhoneScanner& scanner)
    : phone_(phone), control_(control), configs_(configs), scanner_(scanner)
{
}

ProximityConfig ProximityService::activeConfig() const
{
  const AutoConfig& cfg = configs_.config();
  ProximityConfig out;
  out.near = cfg.near;
  out.far = cfg.far;
  out.near_samples = cfg.near_samples;
  out.far_samples = cfg.far_samples;
  out.cooldown_ms = static_cast<int64_t>(cfg.cooldown_s) * 1000;
  out.auto_unlock = cfg.auto_enabled != 0 && cfg.auto_unlock != 0;
  out.auto_lock = cfg.auto_enabled != 0 && cfg.auto_lock != 0;
  return out;
}

void ProximityService::begin()
{
  started_ = true;
  paused_ = false;
  pauseStartedMs_ = 0;
  graceUntilMs_ = 0;
  freshAfterMs_ = 0;
  for (PeerSlot& slot : peers_) {
    slot = PeerSlot();
  }
  hadOnline_ = false;
  lockArmed_ = false;
  lossLockPending_ = false;
  lossRssi_ = 0;
  lastRssiValid_ = false;
  lastRssi_ = 0;
  stayUntilMs_ = 0;
  stayMinutes_ = static_cast<uint16_t>(PROXIMITY_STAY_DEFAULT_MINUTES);
  acGateArmed_ = false;
  acGateArmedAtMs_ = 0;
  retry_ = RetryState();
  inFlight_ = false;
  flightZone_ = ProximityZone::None;
  flightSignalLoss_ = false;
  flightRssi_ = 0;
  flightRetries_ = 0;
  flightSeq_ = 0;
  evtHead_ = 0;
  evtTail_ = 0;
  evtCount_ = 0;
  droppedEvents_ = 0;
  logic_.init(activeConfig());
}

void ProximityService::reconfigure(int64_t now)
{
  bool hasRssi = false;
  int rssi = -127;
  for (const PeerSlot& slot : peers_) {
    if (slot.used && slot.visible && slot.sampleAtMs > 0 && (!hasRssi || slot.rssi > rssi)) {
      rssi = slot.rssi;
      hasRssi = true;
    }
  }
  retry_.active = false;
  lossLockPending_ = false;
  lockArmed_ = false;
  acGateArmed_ = false;
  if (inFlight_) {
    // 在途命令可以完成，但配置已变化，不再按旧配置重试。
    flightRetries_ = PROXIMITY_RETRY_MAX;
  }
  logic_.init(activeConfig());
  if (hasRssi) {
    logic_.prime(rssi);
  }
  freshAfterMs_ = now;
  graceUntilMs_ = now + PROXIMITY_RESUME_GRACE_MS;

  ProximityEvent ev;
  ev.kind = ProximityEventKind::Info;
  copyText(ev.text, sizeof(ev.text), "config_changed");
  pushEvent(ev);
}

bool ProximityService::applyConfig(const AutoConfig& next, const char** why)
{
  if (why != nullptr) {
    *why = nullptr;
  }
  if (started_ && (next.auto_unlock || next.auto_lock) && phone_.bondCount() == 0) {
    if (why != nullptr) {
      *why = "no_bonded_phone";
    }
    return false;
  }
  if (!configs_.apply(next, why)) {
    return false;
  }
  if (started_) {
    reconfigure(nowMs());
  }
  return true;
}

void ProximityService::poll()
{
  if (!started_) {
    return;
  }
  const int64_t now = nowMs();
  if (stayUntilMs_ != 0 && now >= stayUntilMs_) {
    // 驻留到期：清空待触发候选，需重新收到靠近/远离事件才会自动控车。
    stayUntilMs_ = 0;
    logic_.resetCandidate();
  }
  const bool stay = stayActive(now);

  if (inFlight_) {
    handleFlight(now);
  }

  // OTA 会话期间暂停采样与触发
  const bool shouldPause = phone_.pairingWindowActive() || phone_.confirmationPending() ||
                           control_.busy() || inFlight_ || phone_.otaBusy();
  if (shouldPause) {
    if (!paused_) {
      paused_ = true;
      pauseStartedMs_ = now;
      logic_.resetCandidate();
    }
  } else if (paused_) {
    paused_ = false;
    resume(now);
  }

  if (paused_) {
    // 暂停期间不采样、不更新 peer 副本；恢复时由 resume() 冻结时间并重置候选
    return;
  }
  updatePeers(now, false);
  if (now < graceUntilMs_) {
    return;
  }

  if (!stay && retry_.active) {
    if (processRetry(now)) {
      return;
    }
  }

  int rssi = 0;
  const bool fresh = aggregateFresh(now, &rssi);
  if (fresh) {
    lastRssi_ = rssi;
    lastRssiValid_ = true;
    if (!stay && retry_.active) {
      cancelRetryOnSignal(rssi, now);
    }
    if (stay) {
      // 驻留期间继续跟踪分区，但不触发解锁/锁车/失联；退出后需新的感应事件。
      logic_.observe(rssi, now);
      lockArmed_ = false;
      lossLockPending_ = false;
    } else {
      if (rssi >= configs_.config().near) {
        lossLockPending_ = false;
      }
      const ProximityZone event = logic_.observe(rssi, now);
      const AutoConfig& cfg = configs_.config();
      if (logic_.stable() == ProximityZone::Near && cfg.auto_enabled && cfg.auto_lock) {
        lockArmed_ = true;
      }
      if (event != ProximityZone::None) {
        onZoneEvent(event, rssi, now, false);
      }
    }
  }

  if (!stay && lossLockPending_ && !inFlight_ && !retry_.active && visiblePeers() == 0 &&
      logic_.cooldownRemainingMs(now) == 0) {
    fireSignalLossLock(now);
  }
}

void ProximityService::resume(int64_t now)
{
  const int64_t pausedFor = now - pauseStartedMs_;
  for (PeerSlot& slot : peers_) {
    if (!slot.used) {
      continue;
    }
    if (slot.visible) {
      slot.lastSeenMs = now;
    } else if (pausedFor > 0) {
      // 暂停期间在线超时时钟冻结（给离线对端补回暂停时长，避免恢复即超时）
      slot.lastSeenMs += pausedFor;
    }
  }
  freshAfterMs_ = now;
  graceUntilMs_ = now + PROXIMITY_RESUME_GRACE_MS;
  logic_.resetCandidate();
}

ProximityService::PeerSlot* ProximityService::findPeerSlot(uint16_t bondId, const char* addr)
{
  for (PeerSlot& candidate : peers_) {
    if (!candidate.used) {
      continue;
    }
    if (bondId != 0 && candidate.bondId != 0) {
      if (candidate.bondId == bondId) {
        return &candidate;
      }
      continue;
    }
    if (addr != nullptr && strcmp(candidate.addr, addr) == 0) {
      return &candidate;
    }
  }
  return nullptr;
}

ProximityService::PeerSlot* ProximityService::ensurePeerSlot(uint16_t bondId, const char* addr, int64_t now)
{
  PeerSlot* slot = findPeerSlot(bondId, addr);
  if (slot != nullptr) {
    return slot;
  }
  for (PeerSlot& candidate : peers_) {
    if (!candidate.used) {
      candidate = PeerSlot();
      candidate.used = true;
      candidate.bondId = bondId;
      copyText(candidate.addr, sizeof(candidate.addr), addr);
      candidate.visible = true;
      candidate.lastSeenMs = now;
      return &candidate;
    }
  }
  return nullptr;
}

void ProximityService::updatePeers(int64_t now, bool frozen)
{
  for (PeerSlot& slot : peers_) {
    slot.touched = false;
  }

  bool anyPresent = false;

  // 来源一：已认证且 HID 已订阅的连接（APP-only 会话不参与接近判定）
  PhonePeer list[PROXIMITY_MAX_PEERS] = {};
  const size_t count = phone_.copyPeers(list, PROXIMITY_MAX_PEERS);
  for (size_t i = 0; i < count; ++i) {
    if (!list[i].hidReady) {
      continue;
    }
    PeerSlot* slot = ensurePeerSlot(list[i].bondId, list[i].addr, now);
    if (slot == nullptr) {
      continue;
    }
    slot->touched = true;
    anyPresent = true;
    if (!slot->visible) {
      slot->visible = true;
      slot->lastSeenMs = now;
    }
    if (!frozen) {
      slot->lastSeenMs = now;
    }
    slot->hidReady = true;
    if (list[i].hasSample && list[i].sampleAtMs >= slot->sampleAtMs) {
      slot->sampleAtMs = list[i].sampleAtMs;
      slot->rssi = list[i].rssi;
    }
  }

  // 来源二：未连接绑定手机的被动扫描样本
  BoundPhoneScanner::ScanSample samples[BoundPhoneScanner::kMaxSamples] = {};
  const size_t sampleCount = scanner_.copySamples(samples, BoundPhoneScanner::kMaxSamples);
  for (size_t i = 0; i < sampleCount; ++i) {
    if (!samples[i].valid) {
      continue;
    }
    PeerSlot* slot = ensurePeerSlot(samples[i].bondId, samples[i].addr, now);
    if (slot == nullptr) {
      continue;
    }
    slot->touched = true;
    anyPresent = true;
    if (!slot->visible) {
      slot->visible = true;
      slot->lastSeenMs = now;
    }
    if (!frozen) {
      slot->lastSeenMs = now;
    }
    if (samples[i].sampleAtMs >= slot->sampleAtMs) {
      slot->sampleAtMs = samples[i].sampleAtMs;
      slot->rssi = samples[i].rssi;
    }
  }

  if (anyPresent) {
    hadOnline_ = true;
    if (lossLockPending_) {
      lossLockPending_ = false;
      lockArmed_ = false;
    }
  }
  if (frozen) {
    return;
  }

  const int64_t timeoutMs = static_cast<int64_t>(configs_.config().timeout_s) * 1000;
  for (PeerSlot& slot : peers_) {
    if (!slot.used || !slot.visible || slot.touched) {
      continue;
    }
    if (now - slot.lastSeenMs >= timeoutMs) {
      slot.visible = false;
      slot.sampleAtMs = 0;
      slot.rssi = -127;
      slot.hidReady = false;
    }
  }

  if (hadOnline_ && visiblePeers() == 0) {
    handleAllLost(now);
  }
}

void ProximityService::handleAllLost(int64_t now)
{
  hadOnline_ = false;
  const int rssi = lastRssi_;
  const bool wasArmed = lockArmed_;
  logic_.signalLost();
  lastRssiValid_ = false;

  if (retry_.active) {
    cancelRetry("signal_lost", now);
  }

  ProximityEvent ev;
  ev.kind = ProximityEventKind::SignalLost;
  ev.zone = ProximityZone::None;
  ev.signalLoss = true;
  ev.rssi = rssi;
  copyText(ev.action, sizeof(ev.action), "lock");
  pushEvent(ev);

  lockArmed_ = false;
  const AutoConfig& cfg = configs_.config();
  if (!stayActive(now) && cfg.auto_enabled && cfg.auto_lock && wasArmed) {
    lossLockPending_ = true;
    lossRssi_ = rssi;
  }
}

size_t ProximityService::visiblePeers() const
{
  size_t count = 0;
  for (const PeerSlot& slot : peers_) {
    if (slot.used && slot.visible) {
      ++count;
    }
  }
  return count;
}

bool ProximityService::aggregateFresh(int64_t now, int* out) const
{
  bool found = false;
  int best = -127;
  for (const PeerSlot& slot : peers_) {
    if (!slot.used || !slot.visible || slot.sampleAtMs <= 0) {
      continue;
    }
    if (slot.sampleAtMs < freshAfterMs_) {
      continue;
    }
    if (now - slot.sampleAtMs > PROXIMITY_SAMPLE_FRESH_MS) {
      continue;
    }
    if (!found || slot.rssi > best) {
      best = slot.rssi;
      found = true;
    }
  }
  if (found && out != nullptr) {
    *out = best;
  }
  return found;
}

void ProximityService::onZoneEvent(ProximityZone zone, int rssi, int64_t now, bool signalLoss)
{
  if (zone == ProximityZone::Far) {
    lockArmed_ = false;
    lossLockPending_ = false;
  } else {
    lossLockPending_ = false;
  }
  if (retry_.active && retry_.zone != zone) {
    cancelRetry("signal_changed", now);
  }
  submitAction(zone, rssi, signalLoss, 0, now);
}

void ProximityService::submitAction(ProximityZone zone, int rssi, bool signalLoss, uint8_t retries,
                                    int64_t now)
{
  const AutoConfig& cfg = configs_.config();
  const bool unlock = zone == ProximityZone::Near;
  if (stayActive(now)) {
    emitAborted(zone, rssi, signalLoss, retries, "stay_mode");
    return;
  }
  if (!cfg.auto_enabled || (unlock && !cfg.auto_unlock) || (!unlock && !cfg.auto_lock)) {
    emitAborted(zone, rssi, signalLoss, retries, "auto_disabled");
    return;
  }

  BydAccept accept = BYD_ACCEPT_NOT_CONFIGURED;
  if (unlock) {
    BydUnlockOptions opt = {};
    opt.ac_after = cfg.unlock_ac != 0;
    acGateArmed_ = opt.ac_after;
    acGateArmedAtMs_ = now;
    if (opt.ac_after) {
      opt.ac_gate = &ProximityService::acGateThunk;
      opt.ac_gate_ctx = this;
      opt.ac_gate_wait_ms = static_cast<uint32_t>(PROXIMITY_AC_SAMPLE_WAIT_MS);
    }
    accept = control_.unlock(opt);
    if (accept != BYD_ACCEPT_ACCEPTED) {
      acGateArmed_ = false;
    }
  } else {
    BydLockOptions opt = {};
    opt.power_off = cfg.lock_power_off != 0;
    opt.close_windows = cfg.lock_close_windows != 0;
    opt.lock_step_ms = cfg.lock_step_ms;
    opt.retry_lock_41 = true;
    if (opt.power_off) {
      opt.power_cmd = cfg.power_cmd;
    }
    if (opt.close_windows) {
      opt.window_cmd = cfg.window_cmd;
    }
    accept = control_.lock(opt);
  }

  if (accept == BYD_ACCEPT_ACCEPTED) {
    inFlight_ = true;
    flightZone_ = zone;
    flightSignalLoss_ = signalLoss;
    flightRssi_ = rssi;
    flightRetries_ = retries;
    flightSeq_ = control_.resultSeq();
    logic_.startCooldown(now);
    ProximityEvent ev;
    ev.kind = ProximityEventKind::Queued;
    ev.zone = zone;
    ev.signalLoss = signalLoss;
    ev.retries = retries;
    ev.rssi = rssi;
    copyText(ev.action, sizeof(ev.action), actionName(zone));
    pushEvent(ev);
    return;
  }

  const bool retryable = accept == BYD_ACCEPT_BUSY || accept == BYD_ACCEPT_QUEUE_FULL;
  if (retryable && retries < PROXIMITY_RETRY_MAX) {
    scheduleRetry(zone, rssi, signalLoss, retries, now, acceptName(accept));
    return;
  }
  emitAborted(zone, rssi, signalLoss, retries, acceptName(accept));
  logic_.retryBeforeCommand(zone, now);
}

void ProximityService::handleFlight(int64_t now)
{
  const uint32_t seq = control_.resultSeq();
  if (seq == flightSeq_) {
    return;
  }
  inFlight_ = false;
  if (flightZone_ == ProximityZone::Near) {
    acGateArmed_ = false;
  }
  const BydResultInfo& info = control_.lastResult();
  const bool ok = info.result == BYD_RESULT_OK;

  const AutoConfig& cfg = configs_.config();
  if (!ok && info.result == BYD_RESULT_FAIL_BEFORE_TX && flightRetries_ < PROXIMITY_RETRY_MAX &&
      cfg.auto_enabled &&
      ((flightZone_ == ProximityZone::Near && cfg.auto_unlock) ||
       (flightZone_ == ProximityZone::Far && cfg.auto_lock))) {
    scheduleRetry(flightZone_, flightRssi_, flightSignalLoss_, flightRetries_, now, "fail_before_tx");
    return;
  }

  ProximityEvent ev;
  ev.kind = ProximityEventKind::Result;
  ev.zone = flightZone_;
  ev.ok = ok;
  ev.signalLoss = flightSignalLoss_;
  ev.retries = flightRetries_;
  ev.rssi = flightRssi_;
  ev.result = static_cast<uint8_t>(info.result);
  ev.reason = static_cast<uint8_t>(info.reason);
  copyText(ev.action, sizeof(ev.action), actionName(flightZone_));
  pushEvent(ev);

  if (!ok) {
    logic_.retryBeforeCommand(flightZone_, now);
  }
}

void ProximityService::scheduleRetry(ProximityZone zone, int rssi, bool signalLoss, uint8_t usedRetries,
                                     int64_t now, const char* why)
{
  const int64_t delay = usedRetries == 0 ? PROXIMITY_RETRY_DELAY_1_MS : PROXIMITY_RETRY_DELAY_2_MS;
  retry_ = RetryState();
  retry_.active = true;
  retry_.zone = zone;
  retry_.rssi = rssi;
  retry_.signalLoss = signalLoss;
  retry_.retries = static_cast<uint8_t>(usedRetries + 1);
  retry_.dueMs = now + delay;

  ProximityEvent ev;
  ev.kind = ProximityEventKind::Retrying;
  ev.zone = zone;
  ev.signalLoss = signalLoss;
  ev.retries = retry_.retries;
  ev.rssi = rssi;
  ev.delayMs = static_cast<uint16_t>(delay);
  copyText(ev.action, sizeof(ev.action), actionName(zone));
  copyText(ev.text, sizeof(ev.text), why);
  pushEvent(ev);
}

bool ProximityService::processRetry(int64_t now)
{
  if (!retry_.active || now < retry_.dueMs) {
    return false;
  }
  if (paused_ || inFlight_ || control_.busy()) {
    return false;
  }
  const AutoConfig& cfg = configs_.config();
  const bool unlock = retry_.zone == ProximityZone::Near;
  if (!cfg.auto_enabled || (unlock && !cfg.auto_unlock) || (!unlock && !cfg.auto_lock)) {
    cancelRetry("auto_disabled", now);
    return false;
  }

  // 触发后不因手机反向移动或样本过期撤销重试；仅失联重试在信号恢复时取消。
  if (retry_.signalLoss && visiblePeers() > 0) {
    cancelRetry("signal_returned", now);
    return false;
  }
  (void)unlock;

  const RetryState pending = retry_;
  retry_.active = false;
  submitAction(pending.zone, pending.rssi, pending.signalLoss, pending.retries, now);
  return true;
}

void ProximityService::cancelRetry(const char* why, int64_t now)
{
  if (!retry_.active) {
    return;
  }
  const ProximityZone zone = retry_.zone;
  const bool signalLoss = retry_.signalLoss;
  const uint8_t retries = retry_.retries;
  const int rssi = retry_.rssi;
  retry_.active = false;

  ProximityEvent ev;
  ev.kind = ProximityEventKind::Aborted;
  ev.zone = zone;
  ev.signalLoss = signalLoss;
  ev.retries = retries;
  ev.rssi = rssi;
  copyText(ev.action, sizeof(ev.action), actionName(zone));
  copyText(ev.text, sizeof(ev.text), why);
  pushEvent(ev);

  logic_.retryBeforeCommand(zone, now);
}

void ProximityService::cancelRetryOnSignal(int rssi, int64_t now)
{
  (void)rssi;
  if (!retry_.active) {
    return;
  }
  // 触发后反向移动不撤销指令；只有失联重试在任一手机重新出现时取消。
  if (retry_.signalLoss && visiblePeers() > 0) {
    cancelRetry("signal_returned", now);
  }
}

void ProximityService::fireSignalLossLock(int64_t now)
{
  lossLockPending_ = false;
  const AutoConfig& cfg = configs_.config();
  if (stayActive(now) || !cfg.auto_enabled || !cfg.auto_lock) {
    return;
  }
  const int rssi = lossRssi_;
  lockArmed_ = false;
  logic_.startCooldown(now);
  submitAction(ProximityZone::Far, rssi, true, 0, now);
}

void ProximityService::emitAborted(ProximityZone zone, int rssi, bool signalLoss, uint8_t retries,
                                   const char* why)
{
  ProximityEvent ev;
  ev.kind = ProximityEventKind::Aborted;
  ev.zone = zone;
  ev.signalLoss = signalLoss;
  ev.retries = retries;
  ev.rssi = rssi;
  copyText(ev.action, sizeof(ev.action), actionName(zone));
  copyText(ev.text, sizeof(ev.text), why);
  pushEvent(ev);
}

void ProximityService::pushEvent(const ProximityEvent& event)
{
  if (evtCount_ >= PROXIMITY_EVENT_QUEUE_DEPTH) {
    ++droppedEvents_;
    return;
  }
  events_[evtTail_] = event;
  evtTail_ = static_cast<uint8_t>((evtTail_ + 1u) % PROXIMITY_EVENT_QUEUE_DEPTH);
  ++evtCount_;
}

bool ProximityService::takeEvent(ProximityEvent* out)
{
  if (out == nullptr || evtCount_ == 0) {
    return false;
  }
  *out = events_[evtHead_];
  evtHead_ = static_cast<uint8_t>((evtHead_ + 1u) % PROXIMITY_EVENT_QUEUE_DEPTH);
  --evtCount_;
  return true;
}

const AutoConfig& ProximityService::config() const
{
  return configs_.config();
}

const char* ProximityService::zoneName() const
{
  switch (logic_.stable()) {
    case ProximityZone::Near: return "near";
    case ProximityZone::Far: return "far";
    default: return "unknown";
  }
}

bool ProximityService::setStay(bool enabled, uint16_t minutes, int64_t now_ms, const char** why)
{
  if (why != nullptr) {
    *why = nullptr;
  }
  if (enabled) {
    if (minutes < PROXIMITY_STAY_MIN_MINUTES || minutes > PROXIMITY_STAY_MAX_MINUTES) {
      if (why != nullptr) {
        *why = "invalid_stay_minutes";
      }
      return false;
    }
    stayMinutes_ = minutes;
    stayUntilMs_ = now_ms + static_cast<int64_t>(minutes) * 60000;
    retry_.active = false;
    lossLockPending_ = false;
    lockArmed_ = false;
    acGateArmed_ = false;
    logic_.resetCandidate();
  } else {
    stayUntilMs_ = 0;
    retry_.active = false;
    lossLockPending_ = false;
    lockArmed_ = false;
    acGateArmed_ = false;
    logic_.resetCandidate();
    freshAfterMs_ = now_ms;
    graceUntilMs_ = now_ms + PROXIMITY_RESUME_GRACE_MS;
  }
  return true;
}

bool ProximityService::stayActive(int64_t now_ms) const
{
  return stayUntilMs_ > now_ms;
}

uint32_t ProximityService::stayRemainingSec(int64_t now_ms) const
{
  if (stayUntilMs_ <= now_ms) {
    return 0;
  }
  return static_cast<uint32_t>((stayUntilMs_ - now_ms + 999) / 1000);
}

byd_ac_gate_result_t ProximityService::acGateThunk(void* ctx, int64_t deadline_ms)
{
  if (ctx == nullptr) {
    return BYD_AC_GATE_DENY;
  }
  return static_cast<ProximityService*>(ctx)->checkAcGate(deadline_ms);
}

bool ProximityService::hasFreshPhoneSample(int64_t now_ms) const
{
  PhonePeer list[PROXIMITY_MAX_PEERS] = {};
  const size_t count = phone_.copyPeers(list, PROXIMITY_MAX_PEERS);
  for (size_t i = 0; i < count; ++i) {
    if (!list[i].hidReady || !list[i].hasSample || list[i].sampleAtMs <= 0 ||
        list[i].sampleAtMs > now_ms) {
      continue;
    }
    if (now_ms - list[i].sampleAtMs <= PROXIMITY_SAMPLE_FRESH_MS) {
      return true;
    }
  }
  BoundPhoneScanner::ScanSample samples[BoundPhoneScanner::kMaxSamples] = {};
  const size_t sampleCount = scanner_.copySamples(samples, BoundPhoneScanner::kMaxSamples);
  for (size_t i = 0; i < sampleCount; ++i) {
    if (!samples[i].valid || samples[i].sampleAtMs <= 0 || samples[i].sampleAtMs > now_ms) {
      continue;
    }
    if (now_ms - samples[i].sampleAtMs <= PROXIMITY_SAMPLE_FRESH_MS) {
      return true;
    }
  }
  return false;
}

byd_ac_gate_result_t ProximityService::checkAcGate(int64_t deadline_ms) const
{
  const int64_t now = nowMs();
  if (!started_ || !acGateArmed_) {
    return BYD_AC_GATE_DENY;
  }
  const AutoConfig& cfg = configs_.config();
  if (stayUntilMs_ > now || !cfg.auto_enabled || !cfg.auto_unlock || !cfg.unlock_ac) {
    return BYD_AC_GATE_DENY;
  }
  if (logic_.stable() != ProximityZone::Near) {
    return BYD_AC_GATE_DENY;
  }
  if (hasFreshPhoneSample(now)) {
    return BYD_AC_GATE_ALLOW;
  }
  if (now >= deadline_ms) {
    return BYD_AC_GATE_DENY;
  }
  return BYD_AC_GATE_WAIT;
}

const char* ProximityService::stateName() const
{
  if (!started_) {
    return "stopped";
  }
  if (stayActive(nowMs())) {
    return "stay";
  }
  if (paused_) {
    return "paused";
  }
  if (inFlight_) {
    return "busy";
  }
  if (retry_.active) {
    return "retrying";
  }
  if (lossLockPending_) {
    return "loss_lock_pending";
  }
  const AutoConfig& cfg = configs_.config();
  if (!cfg.auto_enabled || (!cfg.auto_unlock && !cfg.auto_lock)) {
    return "disabled";
  }
  return "live";
}

const char* ProximityService::detail(int64_t now_ms) const
{
  if (!started_) {
    return "stopped";
  }
  if (stayActive(now_ms)) {
    return "stay_mode";
  }
  if (paused_) {
    return "paused";
  }
  if (inFlight_) {
    return "busy";
  }
  if (retry_.active) {
    return "retrying";
  }
  if (lossLockPending_) {
    return "loss_lock_pending";
  }
  const AutoConfig& cfg = configs_.config();
  if (!cfg.auto_enabled || (!cfg.auto_unlock && !cfg.auto_lock)) {
    return "auto_disabled";
  }
  int rssi = 0;
  if (!aggregateFresh(now_ms, &rssi)) {
    return lastRssiValid_ ? "signal_stale" : "no_signal";
  }
  return logic_.detail(rssi, now_ms);
}
