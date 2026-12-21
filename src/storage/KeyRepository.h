#pragma once

#include <stddef.h>
#include <stdint.h>

#include <BydControl.h>

class NvsStore;

// 负责密钥与钥匙家族选择在 NVS 中的持久化，并同步到 BydControl。
// 密钥只以二进制记录保存，不输出到日志。
class KeyRepository {
public:
  KeyRepository(NvsStore& nvs, BydControl& byd);

  // 读取 NVS 并注入 BydControl（应在 begin() 之前调用）
  void restoreAll();

  bool hasLegacy() const { return hasLegacy_; }
  bool hasDk() const { return hasDk_; }
  BydKeyFamily family() const { return family_; }

  // why 非空时写入稳定的错误标识（英文短语）
  bool saveLegacy(const BydLegacyKey& key, const char** why);
  bool saveDk(const BydDkKey& key, const char** why);
  bool setFamily(BydKeyFamily family);
  bool clearKeys();
  bool wipeAll();

  bool loadLegacy(BydLegacyKey* out) const;
  bool loadDk(BydDkKey* out) const;

  // 与 BydControl 相同的字段校验规则
  static bool validateLegacy(const BydLegacyKey& key, const char** why);
  static bool validateDk(const BydDkKey& key, const char** why);

private:
  bool persistLegacy(const BydLegacyKey& key) const;
  bool persistDk(const BydDkKey& key) const;
  bool persistFamily(BydKeyFamily family);
  bool loadFamily(BydKeyFamily* out) const;

  NvsStore& nvs_;
  BydControl& byd_;
  BydKeyFamily family_ = BYD_KEY_NONE;
  bool hasLegacy_ = false;
  bool hasDk_ = false;
};
