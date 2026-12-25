#pragma once

#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <vector>

#include <Arduino.h>
#include <BLE.h>

#include "ble/PhoneLink.h"
#include "ble/RpaMatch.h"

class Logger;

// 通过被动扫描识别未连接的已绑定手机（IRK 解析 RPA 或直接身份地址），
// 向接近自动化补充 RSSI 样本。扫描回调只把原始广播拷贝进固定队列，
// RPA 匹配与样本更新均在主循环执行。
class BoundPhoneScanner {
public:
  static constexpr size_t kAdvQueueDepth = 32;
  static constexpr size_t kMaxSamples = CONSOLE_PHONE_MAX_BONDS;

  struct ScanSample {
    bool valid = false;
    uint16_t bondId = 0;
    char addr[18] = {};
    int rssi = -127;
    int64_t sampleAtMs = 0;
  };

  explicit BoundPhoneScanner(PhoneLink& phone);
  BoundPhoneScanner(const BoundPhoneScanner&) = delete;
  BoundPhoneScanner& operator=(const BoundPhoneScanner&) = delete;

  void begin();
  // paused=true 时停止扫描并冻结样本；恢复后由主循环重新启动。
  void poll(int64_t now_ms, bool paused);
  bool active() const { return scanning_; }
  bool irkAvailable() const;

  size_t copySamples(ScanSample* out, size_t cap) const;

private:
  struct AdvReport {
    uint8_t addr[6] = {};
    uint8_t addrType = 0;
    int8_t rssi = 0;
    int64_t atMs = 0;
  };

  struct IrkCache {
    bool valid = false;
    uint16_t bondId = 0;
    uint8_t irk[16] = {};
    RpaMatch::IrkSchedule schedule;
  };

  void onAdv(const BLEAdvertisedDevice& device);
  void drainReports(int64_t now_ms, const PhoneBond* bonds, size_t bondCount);
  const RpaMatch::IrkSchedule* irkScheduleFor(const PhoneBond& bond);

  PhoneLink& phone_;
  BLEScan scan_;
  bool begun_ = false;
  bool scanning_ = false;
  bool everFailed_ = false;
  int64_t nextRetryMs_ = 0;

  AdvReport reports_[kAdvQueueDepth] = {};
  uint8_t reportHead_ = 0;
  uint8_t reportTail_ = 0;
  uint8_t reportCount_ = 0;
  portMUX_TYPE reportMux_ = portMUX_INITIALIZER_UNLOCKED;
  std::atomic<uint32_t> droppedReports_{0};

  ScanSample samples_[kMaxSamples] = {};
  IrkCache irkCache_[kMaxSamples] = {};
};
