#pragma once

#include "../ble/AppGattService.h"
#include "../ble/BoundPhoneScanner.h"
#include "../ble/OtaGattService.h"
#include "../ble/PhoneLink.h"
#include "../console/CommandTable.h"
#include "../console/ConsoleIo.h"
#include "../console/Logger.h"
#include "../ota/EspOtaBackend.h"
#include "../ota/OtaManager.h"
#include "../service/ControlService.h"
#include "../service/ProximityService.h"
#include "../service/RemoteApiService.h"
#include "../storage/AutoConfigRepository.h"
#include "../storage/KeyRepository.h"
#include "../storage/NvsStore.h"

// 应用装配与主循环：控制台 → 服务 → 存储/平台，全部单任务串行执行
class AppContext {
public:
  AppContext();
  void begin();
  void loop();

private:
  static void onLine(const char* line, void* ctx);
  void handleLine(const char* line);
  bool consoleAllowedDuringOta(int argc, char** argv) const;
  bool consoleAllowedDuringConfirm(int argc, char** argv) const;
  void flushEvents();
  void flushPhoneEvents();
  void flushProximityEvents();
  void flushOtaEvents();

  ConsoleIo console_;
  NvsStore nvs_;
  ControlService control_;
  KeyRepository keys_;
  Logger logger_;
  AppGattService appGatt_;
  OtaGattService otaGatt_;
  PhoneLink phone_;
  AutoConfigRepository autoConfig_;
  EspOtaBackend otaBackend_;
  OtaManager ota_;
  BoundPhoneScanner scanner_;
  ProximityService proximity_;
  RemoteApiService remote_;
  CommandTable commands_;
  CommandContext cmdCtx_;
};
