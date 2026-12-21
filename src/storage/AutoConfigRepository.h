#pragma once

#include <stddef.h>
#include <stdint.h>

class NvsStore;

// 接近自动化配置（NVS 键 auto_cfg，带 magic/version/size/CRC 校验）
struct AutoConfig {
  uint8_t auto_enabled = 0;  // 自动控车总开关，默认关闭
  uint8_t auto_unlock = 0;
  uint8_t auto_lock = 0;
  uint8_t unlock_ac = 0;
  uint8_t lock_power_off = 0;
  uint8_t lock_close_windows = 0;
  uint8_t power_cmd = 0x08;
  uint8_t window_cmd = 0x0C;
  int8_t near = -85;
  int8_t far = -90;
  uint16_t cooldown_s = 30;
  uint16_t timeout_s = 45;
  uint8_t near_samples = 1;
  uint8_t far_samples = 3;
  uint16_t lock_step_ms = 1000;  // 复合锁车步骤间隔（0..3000，步进 100）
};

class AutoConfigRepository {
public:
  explicit AutoConfigRepository(NvsStore& nvs);

  // 读取并校验 NVS 记录；缺失/损坏时回退默认值并返回 false
  bool load();
  bool loadedFromNvs() const { return loadedFromNvs_; }
  const AutoConfig& config() const { return config_; }

  // 校验、规范化并持久化；写 NVS 失败时不改变当前运行配置
  bool apply(const AutoConfig& next, const char** why);

  static AutoConfig defaults();
  static bool validate(const AutoConfig& cfg, const char** why);

private:
  bool persist(const AutoConfig& cfg, const char** why);

  NvsStore& nvs_;
  AutoConfig config_;
  bool loadedFromNvs_ = false;
};
