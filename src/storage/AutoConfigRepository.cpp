#include "AutoConfigRepository.h"

#include <stddef.h>
#include <string.h>

#include "NvsStore.h"
#include "app_config.h"
#include "proximity/ProximityLogic.h"
#include "util/Crc.h"

namespace {

constexpr uint32_t kRecordMagic = 0x4155544Fu;  // "AUTO"
constexpr uint16_t kRecordVersion = 1;

struct AutoConfigRecord {
  uint32_t magic;
  uint16_t version;
  uint16_t size;
  AutoConfig config;
  uint32_t crc;
};

static_assert(sizeof(AutoConfig) == 18, "AutoConfig layout changed; bump record version");

uint32_t recordCrc(const AutoConfigRecord& record)
{
  return CrcUtil::crc32(&record, offsetof(AutoConfigRecord, crc));
}

bool isFlag(uint8_t value)
{
  return value == 0 || value == 1;
}

}  // namespace

AutoConfigRepository::AutoConfigRepository(NvsStore& nvs) : nvs_(nvs), config_(defaults()) {}

AutoConfig AutoConfigRepository::defaults()
{
  AutoConfig cfg;
  cfg.auto_enabled = 0;
  cfg.auto_unlock = 0;
  cfg.auto_lock = 0;
  cfg.unlock_ac = 0;
  cfg.lock_power_off = 0;
  cfg.lock_close_windows = 0;
  cfg.power_cmd = 0x08;
  cfg.window_cmd = 0x0C;
  cfg.near = static_cast<int8_t>(PROXIMITY_DEFAULT_NEAR);
  cfg.far = static_cast<int8_t>(PROXIMITY_DEFAULT_FAR);
  cfg.cooldown_s = static_cast<uint16_t>(PROXIMITY_DEFAULT_COOLDOWN_S);
  cfg.timeout_s = static_cast<uint16_t>(PROXIMITY_DEFAULT_TIMEOUT_S);
  cfg.near_samples = static_cast<uint8_t>(PROXIMITY_DEFAULT_NEAR_SAMPLES);
  cfg.far_samples = static_cast<uint8_t>(PROXIMITY_DEFAULT_FAR_SAMPLES);
  cfg.lock_step_ms = static_cast<uint16_t>(PROXIMITY_LOCK_STEP_DEFAULT_MS);
  return cfg;
}

bool AutoConfigRepository::validate(const AutoConfig& cfg, const char** why)
{
  if (!isFlag(cfg.auto_enabled) || !isFlag(cfg.auto_unlock) || !isFlag(cfg.auto_lock) ||
      !isFlag(cfg.unlock_ac) || !isFlag(cfg.lock_power_off) || !isFlag(cfg.lock_close_windows)) {
    if (why != nullptr) *why = "flag_out_of_range";
    return false;
  }
  if (cfg.power_cmd != 0x08 && cfg.power_cmd != 0x09) {
    if (why != nullptr) *why = "power_cmd_invalid";
    return false;
  }
  if (cfg.window_cmd != 0x0C && cfg.window_cmd != 0x0B) {
    if (why != nullptr) *why = "window_cmd_invalid";
    return false;
  }
  if (cfg.lock_step_ms > PROXIMITY_LOCK_STEP_MAX_MS ||
      (cfg.lock_step_ms % PROXIMITY_LOCK_STEP_UNIT_MS) != 0) {
    if (why != nullptr) *why = "invalid_lock_step_ms";
    return false;
  }
  if (!ProximityLogic::validateThresholds(cfg.near, cfg.far, cfg.cooldown_s, cfg.timeout_s,
                                          cfg.near_samples, cfg.far_samples)) {
    if (why != nullptr) *why = "thresholds_or_timing_invalid";
    return false;
  }
  return true;
}

bool AutoConfigRepository::load()
{
  loadedFromNvs_ = false;
  config_ = defaults();

  AutoConfigRecord record = {};
  if (!nvs_.readBlob(PROXIMITY_NVS_KEY, &record, sizeof(record))) {
    return false;
  }
  // 发布 v1 前记录版本保持 1（字段复用原首字节；旧开发板记录请执行 auto reset）
  if (record.magic != kRecordMagic || record.version != kRecordVersion ||
      record.size != sizeof(AutoConfig)) {
    return false;
  }
  if (record.crc != recordCrc(record)) {
    return false;
  }
  const char* why = nullptr;
  if (!validate(record.config, &why)) {
    return false;
  }
  config_ = record.config;
  if (!config_.auto_unlock) {
    config_.unlock_ac = 0;
  }
  loadedFromNvs_ = true;
  return true;
}

bool AutoConfigRepository::persist(const AutoConfig& cfg, const char** why)
{
  AutoConfigRecord record = {};
  record.magic = kRecordMagic;
  record.version = kRecordVersion;
  record.size = sizeof(AutoConfig);
  record.config = cfg;
  record.crc = recordCrc(record);
  if (!nvs_.writeBlob(PROXIMITY_NVS_KEY, &record, sizeof(record))) {
    if (why != nullptr) *why = "nvs_write_failed";
    return false;
  }
  return true;
}

bool AutoConfigRepository::apply(const AutoConfig& next, const char** why)
{
  AutoConfig normalized = next;
  if (!normalized.auto_unlock) {
    normalized.unlock_ac = 0;
  }
  if (!validate(normalized, why)) {
    return false;
  }
  if (!persist(normalized, why)) {
    return false;
  }
  config_ = normalized;
  loadedFromNvs_ = true;
  return true;
}
