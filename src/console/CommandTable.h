#pragma once

#include <stddef.h>

class ConsoleIo;
class ControlService;
class KeyRepository;
class NvsStore;
class Logger;
class CommandTable;
class PhoneLink;
class ProximityService;

// 命令处理器可用的全局上下文（由 AppContext 注入）
struct CommandContext {
  ConsoleIo* console = nullptr;
  ControlService* control = nullptr;
  KeyRepository* keys = nullptr;
  NvsStore* nvs = nullptr;
  Logger* logger = nullptr;
  const CommandTable* table = nullptr;
  PhoneLink* phone = nullptr;
  ProximityService* proximity = nullptr;
};

using CommandHandler = void (*)(int argc, char** argv, CommandContext& ctx);

struct CommandDef {
  const char* name;
  const char* usage;
  const char* summary;
  CommandHandler handler;
};

class CommandTable {
public:
  static constexpr size_t kMaxCommands = 24;

  bool add(const CommandDef& def);
  const CommandDef* find(const char* name) const;
  size_t count() const { return count_; }
  const CommandDef& at(size_t index) const { return items_[index]; }

private:
  CommandDef items_[kMaxCommands] = {};
  size_t count_ = 0;
};
