#pragma once

#include "ota/OtaBackend.h"

// 实机 OTA 后端：Arduino Update 库 + ESP-IDF OTA/分区 API。
class EspOtaBackend : public OtaBackend {
public:
  size_t maxImageSize() override;
  bool begin(size_t size, const char* sha256Hex) override;
  size_t write(const uint8_t* data, size_t len) override;
  bool end(bool evenIfRemaining) override;
  void abort() override;
  bool restoreBootPartition() override;
  bool sha256Supported() override { return true; }
  const char* runningPartition() override;
  const char* errorString() override;
  void reboot() override;
};
