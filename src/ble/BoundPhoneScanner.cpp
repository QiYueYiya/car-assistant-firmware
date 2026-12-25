#include "BoundPhoneScanner.h"

#include <string.h>

#include <esp_timer.h>

#include "ble/RpaMatch.h"
#include "console/Logger.h"

namespace {

int64_t nowMs()
{
  return esp_timer_get_time() / 1000;
}

bool isRpa(const uint8_t addrLe[6])
{
  return (addrLe[5] & 0xC0u) == 0x40u;
}

}  // namespace

BoundPhoneScanner::BoundPhoneScanner(PhoneLink& phone) : phone_(phone) {}

void BoundPhoneScanner::begin()
{
  if (begun_) {
    return;
  }
  scan_ = BLE.getScan();
  if (!scan_) {
    return;
  }
  scan_.setInterval(160);
  scan_.setWindow(32);
  scan_.setActiveScan(false);
  scan_.setFilterDuplicates(false);
  scan_.onResult([this](const BLEAdvertisedDevice& device) { onAdv(device); });
  begun_ = true;
}

bool BoundPhoneScanner::irkAvailable() const
{
  PhoneBond bonds[CONSOLE_PHONE_MAX_BONDS] = {};
  const size_t count = phone_.copyBonds(bonds, CONSOLE_PHONE_MAX_BONDS);
  for (size_t i = 0; i < count; ++i) {
    if (bonds[i].hasIrk) {
      return true;
    }
  }
  return false;
}

void BoundPhoneScanner::onAdv(const BLEAdvertisedDevice& device)
{
  if (!device) {
    return;
  }
  const int8_t rssi = device.getRSSI();
  if (rssi == 127 || rssi > 20 || rssi < -127) {
    return;
  }
  const BTAddress addr = device.getAddress();
  if (!addr || addr.isZero()) {
    return;
  }
  AdvReport report;
  memcpy(report.addr, addr.data(), 6);
  report.addrType = static_cast<uint8_t>(device.getAddressType());
  report.rssi = rssi;
  report.atMs = nowMs();

  taskENTER_CRITICAL(&reportMux_);
  if (reportCount_ < kAdvQueueDepth) {
    reports_[reportTail_] = report;
    reportTail_ = static_cast<uint8_t>((reportTail_ + 1u) % kAdvQueueDepth);
    ++reportCount_;
  } else {
    droppedReports_.fetch_add(1);
  }
  taskEXIT_CRITICAL(&reportMux_);
}

const RpaMatch::IrkSchedule* BoundPhoneScanner::irkScheduleFor(const PhoneBond& bond)
{
  IrkCache* freeSlot = nullptr;
  for (IrkCache& cache : irkCache_) {
    if (cache.valid && cache.bondId == bond.bondId && memcmp(cache.irk, bond.irk, sizeof(cache.irk)) == 0) {
      return &cache.schedule;
    }
    if (!cache.valid && freeSlot == nullptr) {
      freeSlot = &cache;
    }
  }
  if (freeSlot == nullptr) {
    freeSlot = &irkCache_[0];
    for (IrkCache& cache : irkCache_) {
      if (!cache.valid) {
        freeSlot = &cache;
        break;
      }
    }
  }
  memcpy(freeSlot->irk, bond.irk, sizeof(freeSlot->irk));
  freeSlot->bondId = bond.bondId;
  RpaMatch::prepareIrkSchedule(bond.irk, &freeSlot->schedule);
  freeSlot->valid = true;
  return &freeSlot->schedule;
}

void BoundPhoneScanner::drainReports(int64_t now_ms, const PhoneBond* bonds, size_t bondCount)
{
  if (bonds == nullptr) {
    return;
  }
  AdvReport report;
  while (true) {
    bool has = false;
    taskENTER_CRITICAL(&reportMux_);
    if (reportCount_ > 0) {
      report = reports_[reportHead_];
      reportHead_ = static_cast<uint8_t>((reportHead_ + 1u) % kAdvQueueDepth);
      --reportCount_;
      has = true;
    }
    taskEXIT_CRITICAL(&reportMux_);
    if (!has) {
      break;
    }
    int64_t at = report.atMs;
    if (at <= 0 || at > now_ms + 1000) {
      at = now_ms;
    }
    int match = -1;
    bool rpa = report.addrType == static_cast<uint8_t>(BTAddress::Random) && isRpa(report.addr);
    for (size_t i = 0; i < bondCount; ++i) {
      if (bonds[i].connected) {
        continue;
      }
      if (rpa && bonds[i].hasIrk) {
        const RpaMatch::IrkSchedule* schedule = irkScheduleFor(bonds[i]);
        if (schedule != nullptr && RpaMatch::rpaMatchesSchedule(report.addr, *schedule)) {
          match = static_cast<int>(i);
          break;
        }
        continue;
      }
      // 直接身份地址匹配（旧绑定无 IRK 或控制器已解析为 identity 地址）
      const BTAddress bondAddr(bonds[i].addr);
      if (bondAddr && memcmp(bondAddr.data(), report.addr, 6) == 0) {
        match = static_cast<int>(i);
        break;
      }
    }
    if (match < 0) {
      continue;
    }
    const PhoneBond& bond = bonds[static_cast<size_t>(match)];
    ScanSample* slot = nullptr;
    for (ScanSample& candidate : samples_) {
      if (candidate.valid && candidate.bondId == bond.bondId) {
        slot = &candidate;
        break;
      }
    }
    if (slot == nullptr) {
      for (ScanSample& candidate : samples_) {
        if (!candidate.valid) {
          slot = &candidate;
          break;
        }
      }
    }
    if (slot == nullptr) {
      // 所有槽位已满：替换最旧样本
      slot = &samples_[0];
      for (ScanSample& candidate : samples_) {
        if (candidate.sampleAtMs < slot->sampleAtMs) {
          slot = &candidate;
        }
      }
    }
    const bool newer = !slot->valid || slot->bondId != bond.bondId || at >= slot->sampleAtMs;
    if (!newer && slot->valid && slot->bondId == bond.bondId) {
      continue;
    }
    slot->valid = true;
    slot->bondId = bond.bondId;
    strncpy(slot->addr, bond.addr, sizeof(slot->addr) - 1);
    slot->addr[sizeof(slot->addr) - 1] = '\0';
    slot->rssi = report.rssi;
    slot->sampleAtMs = at;
  }
}

void BoundPhoneScanner::poll(int64_t now_ms, bool paused)
{
  if (!begun_) {
    return;
  }
  if (paused) {
    if (scanning_) {
      scan_.stop();
      scanning_ = false;
      scan_.clearResults();
    }
    // 丢弃暂停期间缓存的广播，恢复后只接受新鲜样本
    taskENTER_CRITICAL(&reportMux_);
    reportHead_ = 0;
    reportTail_ = 0;
    reportCount_ = 0;
    taskEXIT_CRITICAL(&reportMux_);
    return;
  }

  PhoneBond bonds[CONSOLE_PHONE_MAX_BONDS] = {};
  const size_t bondCount = phone_.copyBonds(bonds, CONSOLE_PHONE_MAX_BONDS);
  drainReports(now_ms, bonds, bondCount);

  bool needScan = false;
  for (size_t i = 0; i < bondCount; ++i) {
    if (!bonds[i].connected) {
      needScan = true;
      break;
    }
  }

  if (needScan) {
    if (!scanning_ && now_ms >= nextRetryMs_) {
      if (scan_.start(0, false)) {
        scanning_ = true;
        nextRetryMs_ = 0;
      } else {
        nextRetryMs_ = now_ms + 5000;
        if (!everFailed_) {
          everFailed_ = true;
          Logger* logger = Logger::instance();
          if (logger != nullptr) {
            logger->warn("scan", "passive scan start failed; will retry");
          }
        }
      }
    }
  } else if (scanning_) {
    scan_.stop();
    scanning_ = false;
    scan_.clearResults();
    // 已连接绑定不参与扫描，清除其旧样本
    for (ScanSample& sample : samples_) {
      if (!sample.valid) {
        continue;
      }
      for (size_t i = 0; i < bondCount; ++i) {
        if (bonds[i].bondId == sample.bondId && bonds[i].connected) {
          sample = ScanSample();
          break;
        }
      }
    }
  }
}

size_t BoundPhoneScanner::copySamples(ScanSample* out, size_t cap) const
{
  if (out == nullptr || cap == 0) {
    return 0;
  }
  size_t count = 0;
  for (const ScanSample& sample : samples_) {
    if (!sample.valid || count >= cap) {
      continue;
    }
    out[count++] = sample;
  }
  return count;
}
