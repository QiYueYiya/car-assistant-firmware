#include "BootButton.h"

#include <Arduino.h>

#include "console_config.h"

void BootButton::begin()
{
  pinMode(CONSOLE_BOOT_BUTTON_PIN, INPUT_PULLUP);
  initialized_ = true;
  rawPressed_ = false;
  stablePressed_ = false;
  clicked_ = false;
  rawChangedAtMs_ = 0;
  pressedAtMs_ = 0;
}

void BootButton::poll(int64_t now_ms)
{
  if (!initialized_) {
    return;
  }
  const bool raw = digitalRead(CONSOLE_BOOT_BUTTON_PIN) == LOW;
  if (raw != rawPressed_) {
    rawPressed_ = raw;
    rawChangedAtMs_ = now_ms;
  }
  if (rawPressed_ == stablePressed_) {
    return;
  }
  if (now_ms - rawChangedAtMs_ < CONSOLE_BOOT_DEBOUNCE_MS) {
    return;
  }
  stablePressed_ = rawPressed_;
  if (stablePressed_) {
    pressedAtMs_ = now_ms;
    return;
  }
  const int64_t heldMs = now_ms - pressedAtMs_;
  if (heldMs >= CONSOLE_BOOT_CLICK_MIN_MS && heldMs <= CONSOLE_BOOT_CLICK_MAX_MS) {
    clicked_ = true;
  }
}

bool BootButton::takeClick()
{
  if (!clicked_) {
    return false;
  }
  clicked_ = false;
  return true;
}
