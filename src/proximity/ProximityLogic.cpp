#include "ProximityLogic.h"

#include <stddef.h>

#include "app_config.h"

namespace {

int clampSamples(int samples, int min_samples, int max_samples)
{
  if (samples < min_samples) {
    return min_samples;
  }
  if (samples > max_samples) {
    return max_samples;
  }
  return samples;
}

int64_t samplesHoldMs(int samples)
{
  if (samples <= 1) {
    return 0;
  }
  return samples == 2 ? PROXIMITY_HOLD_2_MS : PROXIMITY_HOLD_MS;
}

}  // namespace

ProximityZone ProximityLogic::classify(int rssi, int near, int far)
{
  if (rssi >= near) {
    return ProximityZone::Near;
  }
  if (rssi <= far) {
    return ProximityZone::Far;
  }
  return ProximityZone::None;
}

bool ProximityLogic::validateThresholds(int near, int far, int cooldown_seconds,
                                        int timeout_seconds, int near_samples, int far_samples)
{
  return near >= PROXIMITY_NEAR_MIN && near <= PROXIMITY_NEAR_MAX &&
         far >= PROXIMITY_FAR_MIN && far < near &&
         cooldown_seconds >= static_cast<int>(PROXIMITY_COOLDOWN_MIN_S) &&
         cooldown_seconds <= static_cast<int>(PROXIMITY_COOLDOWN_MAX_S) &&
         timeout_seconds >= static_cast<int>(PROXIMITY_TIMEOUT_MIN_S) &&
         timeout_seconds <= static_cast<int>(PROXIMITY_TIMEOUT_MAX_S) &&
         near_samples >= static_cast<int>(PROXIMITY_NEAR_SAMPLES_MIN) &&
         near_samples <= static_cast<int>(PROXIMITY_NEAR_SAMPLES_MAX) &&
         far_samples >= static_cast<int>(PROXIMITY_FAR_SAMPLES_MIN) &&
         far_samples <= static_cast<int>(PROXIMITY_FAR_SAMPLES_MAX);
}

void ProximityLogic::init(const ProximityConfig& cfg)
{
  near_ = cfg.near;
  far_ = cfg.far;
  near_samples_ = clampSamples(cfg.near_samples, static_cast<int>(PROXIMITY_NEAR_SAMPLES_MIN),
                               static_cast<int>(PROXIMITY_NEAR_SAMPLES_MAX));
  far_samples_ = clampSamples(cfg.far_samples, static_cast<int>(PROXIMITY_FAR_SAMPLES_MIN),
                              static_cast<int>(PROXIMITY_FAR_SAMPLES_MAX));
  cooldown_ms_ = cfg.cooldown_ms > 0 ? cfg.cooldown_ms : 0;
  auto_unlock_ = cfg.auto_unlock;
  auto_lock_ = cfg.auto_lock;

  stable_ = ProximityZone::None;
  previous_ = ProximityZone::None;
  candidate_ = ProximityZone::None;
  samples_ = 0;
  since_ms_ = 0;
  next_command_ms_ = 0;
}

void ProximityLogic::resetCandidate()
{
  candidate_ = ProximityZone::None;
  samples_ = 0;
}

void ProximityLogic::prime(int rssi)
{
  stable_ = classify(rssi, near_, far_);
  previous_ = ProximityZone::None;
  resetCandidate();
}

void ProximityLogic::signalLost()
{
  stable_ = ProximityZone::None;
  previous_ = ProximityZone::None;
  resetCandidate();
}

ProximityZone ProximityLogic::observe(int rssi, int64_t now_ms)
{
  const ProximityZone zone = classify(rssi, near_, far_);
  if (zone == ProximityZone::None || zone == stable_) {
    resetCandidate();
    return ProximityZone::None;
  }
  if (zone != candidate_) {
    candidate_ = zone;
    samples_ = 1;
    since_ms_ = now_ms;
  } else {
    ++samples_;
  }

  const int min_samples = zone == ProximityZone::Near ? near_samples_ : far_samples_;
  const int64_t hold_ms = samplesHoldMs(min_samples);
  const bool enabled = zone == ProximityZone::Near ? auto_unlock_ : auto_lock_;
  if (samples_ < min_samples || now_ms - since_ms_ < hold_ms ||
      (enabled && now_ms < next_command_ms_)) {
    return ProximityZone::None;
  }

  previous_ = stable_;
  stable_ = zone;
  resetCandidate();
  // 启动后首次直接看到 Far 只记录稳定区，不触发锁车
  if (previous_ == ProximityZone::None && zone == ProximityZone::Far) {
    return ProximityZone::None;
  }
  if (!enabled) {
    return ProximityZone::None;
  }
  next_command_ms_ = now_ms + cooldown_ms_;
  return zone;
}

void ProximityLogic::retryBeforeCommand(ProximityZone event, int64_t now_ms)
{
  if (stable_ != event) {
    return;
  }
  stable_ = previous_;
  resetCandidate();
  next_command_ms_ = now_ms + 5000;
}

void ProximityLogic::startCooldown(int64_t now_ms)
{
  next_command_ms_ = now_ms + cooldown_ms_;
}

int64_t ProximityLogic::cooldownRemainingMs(int64_t now_ms) const
{
  if (next_command_ms_ <= now_ms) {
    return 0;
  }
  return next_command_ms_ - now_ms;
}

int ProximityLogic::cooldownSecondsRemaining(int64_t now_ms) const
{
  const int64_t remaining = cooldownRemainingMs(now_ms);
  return static_cast<int>((remaining + 999) / 1000);
}

bool ProximityLogic::handled(ProximityZone zone) const
{
  return zone != ProximityZone::None && stable_ == zone;
}

const char* ProximityLogic::detail(int rssi, int64_t now_ms) const
{
  const ProximityZone zone = classify(rssi, near_, far_);
  if (zone == ProximityZone::None) {
    return "between_thresholds";
  }
  if (zone == ProximityZone::Near && !auto_unlock_) {
    return "auto_unlock_off";
  }
  if (zone == ProximityZone::Far && !auto_lock_) {
    return "auto_lock_off";
  }
  if (cooldownSecondsRemaining(now_ms) > 0) {
    return "cooldown";
  }
  if (handled(zone)) {
    return zone == ProximityZone::Near ? "handled_near" : "handled_far";
  }
  return zone == ProximityZone::Near ? "confirming_near" : "confirming_far";
}

bool ProximityLogic::selfCheck()
{
  ProximityLogic logic;

  auto hold_signal = [](ProximityLogic* l, int rssi, int64_t t) {
    if (l->observe(rssi, t) != ProximityZone::None) return ProximityZone::None;
    if (l->observe(rssi, t + 400) != ProximityZone::None) return ProximityZone::None;
    return l->observe(rssi, t + 900);
  };

  auto init = [](ProximityLogic* l, int near, int far, int cooldown, bool unlock, bool lock, int samples) {
    ProximityConfig cfg;
    cfg.near = near;
    cfg.far = far;
    cfg.cooldown_ms = static_cast<int64_t>(cooldown) * 1000;
    cfg.auto_unlock = unlock;
    cfg.auto_lock = lock;
    cfg.near_samples = samples;
    cfg.far_samples = static_cast<int>(PROXIMITY_DEFAULT_FAR_SAMPLES);
    l->init(cfg);
  };

  // 1. Approach -> cooldown -> depart -> cooldown -> approach (3-sample mode)
  init(&logic, -70, -82, 30, true, true, 3);
  if (hold_signal(&logic, -52, 1000) != ProximityZone::Near) return false;
  if (logic.observe(-52, 12000) != ProximityZone::None) return false;
  if (logic.cooldownSecondsRemaining(12000) != 20) return false;
  if (hold_signal(&logic, -87, 33000) != ProximityZone::Far) return false;
  if (logic.observe(-52, 34000) != ProximityZone::None) return false;
  if (logic.observe(-52, 35000) != ProximityZone::None) return false;
  if (logic.observe(-52, 64000) != ProximityZone::Near) return false;

  // 2. Startup far suppression then near triggers
  init(&logic, -70, -82, 5, true, true, 3);
  if (hold_signal(&logic, -87, 1000) != ProximityZone::None) return false;
  if (hold_signal(&logic, -52, 3000) != ProximityZone::Near) return false;

  // 3. Pre-command retry preserves previous state and enforces 5s delay
  init(&logic, -70, -82, 30, true, true, 3);
  if (hold_signal(&logic, -52, 1000) != ProximityZone::Near) return false;
  logic.retryBeforeCommand(ProximityZone::Near, 3000);
  if (logic.observe(-52, 4000) != ProximityZone::None) return false;
  if (logic.observe(-52, 5000) != ProximityZone::None) return false;
  if (logic.observe(-52, 7999) != ProximityZone::None) return false;
  if (logic.observe(-52, 8000) != ProximityZone::Near) return false;

  // 4. Far retry before command
  init(&logic, -70, -82, 5, true, true, 3);
  if (hold_signal(&logic, -52, 1000) != ProximityZone::Near) return false;
  if (hold_signal(&logic, -87, 8000) != ProximityZone::Far) return false;
  logic.retryBeforeCommand(ProximityZone::Far, 10000);
  if (logic.observe(-87, 11000) != ProximityZone::None) return false;
  if (logic.observe(-87, 12000) != ProximityZone::None) return false;
  if (logic.observe(-87, 15000) != ProximityZone::Far) return false;

  // 5. Jitter resets candidate samples
  init(&logic, -70, -82, 5, true, true, 3);
  if (logic.observe(-52, 1000) != ProximityZone::None) return false;
  if (logic.observe(-75, 1400) != ProximityZone::None) return false;
  if (logic.observe(-52, 1800) != ProximityZone::None) return false;
  if (logic.observe(-52, 2200) != ProximityZone::None) return false;
  if (logic.observe(-52, 2700) != ProximityZone::Near) return false;
  if (logic.observe(-75, 2900) != ProximityZone::None) return false;
  if (logic.observe(-52, 3000) != ProximityZone::None) return false;

  // 6. Signal loss rearms handled state while preserving cooldown
  init(&logic, -70, -82, 30, true, true, 3);
  if (hold_signal(&logic, -53, 1000) != ProximityZone::Near) return false;
  logic.signalLost();
  if (logic.handled(ProximityZone::Near)) return false;
  if (hold_signal(&logic, -53, 5000) != ProximityZone::None) return false;
  if (logic.observe(-53, 31899) != ProximityZone::None) return false;
  if (logic.observe(-53, 31900) != ProximityZone::Near) return false;

  // 7. Independent unlock-only / lock-only / neither switches
  init(&logic, -70, -82, 30, false, true, 3);
  if (hold_signal(&logic, -52, 1000) != ProximityZone::None) return false;
  if (hold_signal(&logic, -87, 3000) != ProximityZone::Far) return false;
  init(&logic, -70, -82, 5, true, false, 3);
  if (hold_signal(&logic, -52, 1000) != ProximityZone::Near) return false;
  if (hold_signal(&logic, -87, 3000) != ProximityZone::None) return false;
  if (hold_signal(&logic, -52, 8000) != ProximityZone::Near) return false;
  init(&logic, -70, -82, 5, false, false, 3);
  if (hold_signal(&logic, -52, 1000) != ProximityZone::None) return false;
  if (hold_signal(&logic, -87, 3000) != ProximityZone::None) return false;

  // 8. Instant 1-sample near unlock while keeping 3-sample + 800ms far lock
  init(&logic, -98, -105, 30, true, true, 1);
  if (logic.observe(-95, 1000) != ProximityZone::Near) return false;
  if (logic.observe(-85, 2000) != ProximityZone::None) return false;
  if (logic.observe(-106, 32000) != ProximityZone::None) return false;
  if (logic.observe(-106, 32400) != ProximityZone::None) return false;
  if (logic.observe(-106, 32900) != ProximityZone::Far) return false;
  if (logic.observe(-95, 62899) != ProximityZone::None) return false;
  if (logic.observe(-95, 62900) != ProximityZone::Near) return false;
  logic.signalLost();
  if (logic.observe(-95, 92900) != ProximityZone::Near) return false;

  // 9. 2-sample near unlock requires 2 samples and 300ms hold
  init(&logic, -90, -102, 5, true, false, 2);
  if (logic.observe(-88, 1000) != ProximityZone::None) return false;
  if (logic.observe(-88, 1200) != ProximityZone::None) return false;
  if (logic.observe(-88, 1300) != ProximityZone::Near) return false;

  // 10. prime() records current zone without firing an action
  init(&logic, -70, -82, 30, true, true, 1);
  logic.prime(-52);
  if (logic.stable() != ProximityZone::Near) return false;
  if (logic.observe(-52, 1000) != ProximityZone::None) return false;
  logic.prime(-87);
  if (logic.stable() != ProximityZone::Far) return false;
  if (logic.cooldownSecondsRemaining(1000) != 0) return false;

  // 11. Threshold validation bounds
  if (!ProximityLogic::validateThresholds(-85, -90, 30, 45, 1, 3)) return false;
  if (!ProximityLogic::validateThresholds(-20, -21, 5, 8, 3, 1)) return false;
  if (!ProximityLogic::validateThresholds(-100, -110, 3600, 300, 1, 3)) return false;
  if (ProximityLogic::validateThresholds(-85, -85, 30, 45, 1, 3)) return false;
  if (ProximityLogic::validateThresholds(-85, -90, 4, 45, 1, 3)) return false;
  if (ProximityLogic::validateThresholds(-85, -90, 30, 7, 1, 3)) return false;
  if (ProximityLogic::validateThresholds(-85, -90, 30, 45, 0, 3)) return false;
  if (ProximityLogic::validateThresholds(-85, -90, 30, 45, 4, 3)) return false;
  if (ProximityLogic::validateThresholds(-85, -90, 30, 45, 1, 0)) return false;
  if (ProximityLogic::validateThresholds(-85, -90, 30, 45, 1, 4)) return false;
  if (ProximityLogic::validateThresholds(-19, -90, 30, 45, 1, 3)) return false;
  if (ProximityLogic::validateThresholds(-85, -111, 30, 45, 1, 3)) return false;

  return true;
}
