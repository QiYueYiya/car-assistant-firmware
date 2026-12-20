#pragma once

#include <stddef.h>
#include <stdint.h>

namespace StrUtil {

bool equalsIgnoreCase(const char* a, const char* b);

// 仅接受纯十进制数字，且不溢出 uint32_t
bool parseU32Decimal(const char* text, uint32_t* out);

// 接受可选负号的十进制整数，范围 int32_t
bool parseI32Decimal(const char* text, int32_t* out);

}  // namespace StrUtil
