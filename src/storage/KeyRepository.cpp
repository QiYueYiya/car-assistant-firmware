#include "KeyRepository.h"

#include <stddef.h>
#include <string.h>

#include "NvsStore.h"
#include "util/Crc.h"
#include "util/LegacyPwd.h"

namespace {

constexpr const char* kNvsKeyLegacy = "legacy";
constexpr const char* kNvsKeyDk = "dk";
constexpr const char* kNvsKeyFamily = "family";

constexpr uint32_t kRecordMagic = 0x4259444Bu;  // "BYDK"
constexpr uint16_t kRecordVersion = 1;

struct RecordHeader {
  uint32_t magic;
  uint16_t version;
  uint16_t size;
};

struct LegacyRecord {
  RecordHeader header;
  BydLegacyKey key;
  uint32_t crc;
};

struct DkRecord {
  RecordHeader header;
  BydDkKey key;
  uint32_t crc;
};

uint32_t recordCrc(const void* record, size_t crcOffset)
{
  return CrcUtil::crc32(record, crcOffset);
}

bool macValid(const uint8_t mac[BYD_MAC_LEN])
{
  bool allZero = true;
  bool allOnes = true;
  for (size_t i = 0; i < BYD_MAC_LEN; ++i) {
    if (mac[i] != 0x00) {
      allZero = false;
    }
    if (mac[i] != 0xFF) {
      allOnes = false;
    }
  }
  return !allZero && !allOnes;
}

bool addrTypeValid(uint8_t addrType)
{
  return addrType == 0 || addrType == 1;
}

bool isAsciiDigit(uint8_t c)
{
  return c >= '0' && c <= '9';
}

}  // namespace

KeyRepository::KeyRepository(NvsStore& nvs, BydControl& byd) : nvs_(nvs), byd_(byd) {}

bool KeyRepository::validateLegacy(const BydLegacyKey& key, const char** why)
{
  if (!macValid(key.mac)) {
    if (why != nullptr) *why = "mac_all_zero_or_ff";
    return false;
  }
  if (!addrTypeValid(key.addr_type)) {
    if (why != nullptr) *why = "addr_type_invalid";
    return false;
  }
  bool allDigits = true;
  bool allZeroDigits = true;
  for (size_t i = 0; i < BYD_LEGACY_UID_LEN; ++i) {
    if (!isAsciiDigit(key.uid[i])) {
      allDigits = false;
    }
    if (key.uid[i] != '0') {
      allZeroDigits = false;
    }
  }
  if (!allDigits) {
    if (why != nullptr) *why = "uid_not_digits";
    return false;
  }
  if (allZeroDigits) {
    if (why != nullptr) *why = "uid_all_zero";
    return false;
  }
  if (!LegacyPwd::validateHex28(key.pwd, why)) {
    return false;
  }
  return true;
}

bool KeyRepository::validateDk(const BydDkKey& key, const char** why)
{
  if (!macValid(key.mac)) {
    if (why != nullptr) *why = "mac_all_zero_or_ff";
    return false;
  }
  if (!addrTypeValid(key.addr_type)) {
    if (why != nullptr) *why = "addr_type_invalid";
    return false;
  }
  if (key.dk_len < 1 || key.dk_len > BYD_DK_MAX_LEN) {
    if (why != nullptr) *why = "dk_len_out_of_range";
    return false;
  }
  bool dkAllZero = true;
  for (size_t i = 0; i < key.dk_len; ++i) {
    if (key.dk[i] != 0) {
      dkAllZero = false;
      break;
    }
  }
  if (dkAllZero) {
    if (why != nullptr) *why = "dk_all_zero";
    return false;
  }
  return true;
}

bool KeyRepository::persistLegacy(const BydLegacyKey& key) const
{
  LegacyRecord record = {};
  record.header.magic = kRecordMagic;
  record.header.version = kRecordVersion;
  record.header.size = static_cast<uint16_t>(sizeof(BydLegacyKey));
  record.key = key;
  record.crc = recordCrc(&record, offsetof(LegacyRecord, crc));
  return nvs_.writeBlob(kNvsKeyLegacy, &record, sizeof(record));
}

bool KeyRepository::persistDk(const BydDkKey& key) const
{
  DkRecord record = {};
  record.header.magic = kRecordMagic;
  record.header.version = kRecordVersion;
  record.header.size = static_cast<uint16_t>(sizeof(BydDkKey));
  record.key = key;
  record.crc = recordCrc(&record, offsetof(DkRecord, crc));
  return nvs_.writeBlob(kNvsKeyDk, &record, sizeof(record));
}

bool KeyRepository::persistFamily(BydKeyFamily family)
{
  const uint8_t value = static_cast<uint8_t>(family);
  return nvs_.writeBlob(kNvsKeyFamily, &value, 1);
}

bool KeyRepository::loadFamily(BydKeyFamily* out) const
{
  uint8_t value = 0;
  if (!nvs_.readBlob(kNvsKeyFamily, &value, 1)) {
    return false;
  }
  if (value != BYD_KEY_NONE && value != BYD_KEY_LEGACY && value != BYD_KEY_DK) {
    return false;
  }
  *out = static_cast<BydKeyFamily>(value);
  return true;
}

bool KeyRepository::loadLegacy(BydLegacyKey* out) const
{
  if (out == nullptr) {
    return false;
  }
  LegacyRecord record = {};
  if (!nvs_.readBlob(kNvsKeyLegacy, &record, sizeof(record))) {
    return false;
  }
  if (record.header.magic != kRecordMagic || record.header.version != kRecordVersion ||
      record.header.size != sizeof(BydLegacyKey)) {
    return false;
  }
  if (record.crc != recordCrc(&record, offsetof(LegacyRecord, crc))) {
    return false;
  }
  if (!validateLegacy(record.key, nullptr)) {
    return false;
  }
  *out = record.key;
  return true;
}

bool KeyRepository::loadDk(BydDkKey* out) const
{
  if (out == nullptr) {
    return false;
  }
  DkRecord record = {};
  if (!nvs_.readBlob(kNvsKeyDk, &record, sizeof(record))) {
    return false;
  }
  if (record.header.magic != kRecordMagic || record.header.version != kRecordVersion ||
      record.header.size != sizeof(BydDkKey)) {
    return false;
  }
  if (record.crc != recordCrc(&record, offsetof(DkRecord, crc))) {
    return false;
  }
  if (!validateDk(record.key, nullptr)) {
    return false;
  }
  *out = record.key;
  return true;
}

void KeyRepository::restoreAll()
{
  hasLegacy_ = false;
  hasDk_ = false;

  BydLegacyKey legacy = {};
  if (loadLegacy(&legacy) && byd_.setLegacyKey(legacy)) {
    hasLegacy_ = true;
  }

  BydDkKey dk = {};
  if (loadDk(&dk) && byd_.setDkKey(dk)) {
    hasDk_ = true;
  }

  family_ = BYD_KEY_NONE;
  BydKeyFamily storedFamily = BYD_KEY_NONE;
  if (loadFamily(&storedFamily)) {
    family_ = storedFamily;
  }
  byd_.setPreferredFamily(family_);
}

bool KeyRepository::saveLegacy(const BydLegacyKey& key, const char** why)
{
  if (!validateLegacy(key, why)) {
    return false;
  }
  if (!persistLegacy(key)) {
    if (why != nullptr) *why = "nvs_write_failed";
    return false;
  }
  if (!byd_.setLegacyKey(key)) {
    if (why != nullptr) *why = "control_rejected_key";
    return false;
  }
  hasLegacy_ = true;
  return true;
}

bool KeyRepository::saveDk(const BydDkKey& key, const char** why)
{
  if (!validateDk(key, why)) {
    return false;
  }
  if (!persistDk(key)) {
    if (why != nullptr) *why = "nvs_write_failed";
    return false;
  }
  if (!byd_.setDkKey(key)) {
    if (why != nullptr) *why = "control_rejected_key";
    return false;
  }
  hasDk_ = true;
  return true;
}

bool KeyRepository::setFamily(BydKeyFamily family)
{
  if (family != BYD_KEY_NONE && family != BYD_KEY_LEGACY && family != BYD_KEY_DK) {
    return false;
  }
  if (!persistFamily(family)) {
    return false;
  }
  family_ = family;
  byd_.setPreferredFamily(family_);
  return true;
}

bool KeyRepository::clearKeys()
{
  nvs_.remove(kNvsKeyLegacy);
  nvs_.remove(kNvsKeyDk);
  byd_.clearKeys();
  hasLegacy_ = false;
  hasDk_ = false;
  return true;
}

bool KeyRepository::wipeAll()
{
  const bool cleared = nvs_.clear();
  byd_.clearKeys();
  byd_.setPreferredFamily(BYD_KEY_NONE);
  hasLegacy_ = false;
  hasDk_ = false;
  family_ = BYD_KEY_NONE;
  return cleared;
}
