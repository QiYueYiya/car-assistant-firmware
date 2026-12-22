#pragma once

#include <stdint.h>

// 阈值分区（沿用参考固件 pppos-probe 的 hysteresis 规则）
enum class ProximityZone : uint8_t {
  None = 0,
  Near = 1,
  Far = 2,
};

struct ProximityConfig {
  int near = -85;
  int far = -90;
  int near_samples = 1;
  int far_samples = 3;
  int64_t cooldown_ms = 30000;
  bool auto_unlock = false;
  bool auto_lock = false;
};

// 纯 C++ 接近判定状态机（无 Arduino/NVS 依赖，可在主机端单测）：
// - 靠近/远离：分别需 near_samples / far_samples 包与 0/300/800 ms 保持时间
// - 启动后首个稳定 Far 不触发锁车（仅记录稳定区）
// - 解锁/锁车共享冷却，从触发稳定区切换时起算
class ProximityLogic {
public:
  void init(const ProximityConfig& cfg);

  // 把当前 RSSI 直接标记为稳定区，不触发事件（用于恢复采样/配置切换防误触发）
  void prime(int rssi);

  // 喂入一次 RSSI 样本；仅当越过阈值并满足确认条件且开关有效时返回目标区，否则返回 None
  ProximityZone observe(int rssi, int64_t now_ms);

  void resetCandidate();
  void signalLost();
  void retryBeforeCommand(ProximityZone event, int64_t now_ms);

  // 从 now_ms 起重新开始共享冷却（命令入队、失联锁车入队时调用）
  void startCooldown(int64_t now_ms);

  bool handled(ProximityZone zone) const;
  int64_t cooldownRemainingMs(int64_t now_ms) const;
  int cooldownSecondsRemaining(int64_t now_ms) const;
  const char* detail(int rssi, int64_t now_ms) const;

  static ProximityZone classify(int rssi, int near, int far);
  static bool validateThresholds(int near, int far, int cooldown_seconds,
                                 int timeout_seconds, int near_samples, int far_samples);
  static bool selfCheck();

  ProximityZone stable() const { return stable_; }
  ProximityZone previous() const { return previous_; }
  ProximityZone candidate() const { return candidate_; }
  int samples() const { return samples_; }
  int near() const { return near_; }
  int far() const { return far_; }
  int nearSamples() const { return near_samples_; }
  int farSamples() const { return far_samples_; }

private:
  int near_ = -85;
  int far_ = -90;
  int near_samples_ = 1;
  int far_samples_ = 3;
  int64_t cooldown_ms_ = 30000;
  bool auto_unlock_ = false;
  bool auto_lock_ = false;

  ProximityZone stable_ = ProximityZone::None;
  ProximityZone previous_ = ProximityZone::None;
  ProximityZone candidate_ = ProximityZone::None;
  int samples_ = 0;
  int64_t since_ms_ = 0;
  int64_t next_command_ms_ = 0;
};
