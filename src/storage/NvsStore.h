#pragma once

#include <stddef.h>
#include <stdint.h>

#include <Preferences.h>

// NVS 命名空间存储封装（只保存二进制记录）
class NvsStore {
public:
  bool begin();
  bool isOpen() const { return open_; }

  bool readBlob(const char* key, void* out, size_t expectedLen);
  bool writeBlob(const char* key, const void* data, size_t len);
  bool remove(const char* key);
  bool clear();

private:
  Preferences prefs_;
  bool open_ = false;
};
