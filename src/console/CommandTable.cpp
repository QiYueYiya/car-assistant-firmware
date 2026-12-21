#include "CommandTable.h"

#include "util/Str.h"

bool CommandTable::add(const CommandDef& def)
{
  if (count_ >= kMaxCommands || def.name == nullptr || def.handler == nullptr) {
    return false;
  }
  if (find(def.name) != nullptr) {
    return false;
  }
  items_[count_++] = def;
  return true;
}

const CommandDef* CommandTable::find(const char* name) const
{
  if (name == nullptr) {
    return nullptr;
  }
  for (size_t i = 0; i < count_; ++i) {
    if (StrUtil::equalsIgnoreCase(items_[i].name, name)) {
      return &items_[i];
    }
  }
  return nullptr;
}
