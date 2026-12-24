#pragma once

#include <stddef.h>
#include <stdint.h>

// OTA 底层抽象：实机由 Update/ESP-IDF 实现，主机测试可注入模拟 Flash。
class OtaBackend {
public:
  virtual ~OtaBackend() = default;

  // 目标 OTA 分区可容纳的最大镜像字节数，0 表示不可用。
  virtual size_t maxImageSize() = 0;
  // 开始写入：分配目标分区、设置期望 SHA-256（64 位小写十六进制字符串）。
  virtual bool begin(size_t size, const char* sha256Hex) = 0;
  // 写入固件数据，返回实际写入字节数。
  virtual size_t write(const uint8_t* data, size_t len) = 0;
  // 完成并校验（Update.end(true)）；成功后将目标分区设为下次启动分区。
  virtual bool end(bool evenIfRemaining) = 0;
  virtual void abort() = 0;
  // 将启动分区恢复为当前运行分区（用于 finish 后、apply 前中止）。
  virtual bool restoreBootPartition() = 0;
  virtual bool sha256Supported() = 0;
  virtual const char* runningPartition() = 0;
  virtual const char* errorString() = 0;
  virtual void reboot() = 0;
};
