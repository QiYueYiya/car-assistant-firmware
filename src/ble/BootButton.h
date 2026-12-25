#pragma once

#include <stdint.h>

// BOOT 按键（GPIO9，低有效）：50 ms 去抖，仅上报 20..800 ms 单击。
// 上电/复位时按住不产生单击；poll() 非阻塞。
class BootButton {
public:
  void begin();
  void poll(int64_t now_ms);

  bool takeClick();
  bool pressed() const { return stablePressed_; }

private:
  bool initialized_ = false;
  bool rawPressed_ = false;
  bool stablePressed_ = false;
  bool clicked_ = false;
  int64_t rawChangedAtMs_ = 0;
  int64_t pressedAtMs_ = 0;
};
