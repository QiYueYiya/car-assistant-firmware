#include "EspOtaBackend.h"

#include <Arduino.h>
#include <Update.h>
#include <esp_ota_ops.h>

namespace {

const esp_partition_t* nextUpdatePartition()
{
  return esp_ota_get_next_update_partition(nullptr);
}

}  // namespace

size_t EspOtaBackend::maxImageSize()
{
  const esp_partition_t* part = nextUpdatePartition();
  return part != nullptr ? static_cast<size_t>(part->size) : 0;
}

bool EspOtaBackend::begin(size_t size, const char* sha256Hex)
{
  if (sha256Hex == nullptr || strlen(sha256Hex) != 64) {
    return false;
  }
  if (!Update.begin(size, U_FLASH)) {
    return false;
  }
  if (!Update.setSHA256(sha256Hex)) {
    Update.abort();
    return false;
  }
  return true;
}

size_t EspOtaBackend::write(const uint8_t* data, size_t len)
{
  if (data == nullptr) {
    return 0;
  }
  return Update.write(const_cast<uint8_t*>(data), len);
}

bool EspOtaBackend::end(bool evenIfRemaining)
{
  return Update.end(evenIfRemaining);
}

void EspOtaBackend::abort()
{
  Update.abort();
}

bool EspOtaBackend::restoreBootPartition()
{
  const esp_partition_t* running = esp_ota_get_running_partition();
  return running != nullptr && esp_ota_set_boot_partition(running) == ESP_OK;
}

const char* EspOtaBackend::runningPartition()
{
  const esp_partition_t* running = esp_ota_get_running_partition();
  return running != nullptr ? running->label : "unknown";
}

const char* EspOtaBackend::errorString()
{
  const char* text = Update.errorString();
  return text != nullptr ? text : "unknown";
}

void EspOtaBackend::reboot()
{
  ESP.restart();
}
