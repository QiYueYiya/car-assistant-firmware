#pragma once

namespace ResetControl {

// 立即重启（调用前应确保控制台输出已刷新）
void rebootNow();

const char* resetReasonName();

}  // namespace ResetControl
