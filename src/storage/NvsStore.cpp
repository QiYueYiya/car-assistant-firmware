#include "NvsStore.h"

#include "app_config.h"

bool NvsStore::begin()
{
  if (open_) {
    return true;
  }
  open_ = prefs_.begin(CONSOLE_NVS_NAMESPACE, false);
  return open_;
}

bool NvsStore::readBlob(const char* key, void* out, size_t expectedLen)
{
  if (!open_ || key == nullptr || out == nullptr || expectedLen == 0) {
    return false;
  }
  const size_t stored = prefs_.getBytesLength(key);
  if (stored != expectedLen) {
    return false;
  }
  return prefs_.getBytes(key, out, expectedLen) == expectedLen;
}

bool NvsStore::writeBlob(const char* key, const void* data, size_t len)
{
  if (!open_ || key == nullptr || data == nullptr || len == 0) {
    return false;
  }
  return prefs_.putBytes(key, data, len) == len;
}

bool NvsStore::remove(const char* key)
{
  if (!open_ || key == nullptr) {
    return false;
  }
  return prefs_.remove(key);
}

bool NvsStore::clear()
{
  if (!open_) {
    return false;
  }
  return prefs_.clear();
}
