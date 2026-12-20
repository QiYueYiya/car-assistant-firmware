#pragma once

#include <stddef.h>
#include <stdint.h>

namespace CrcUtil {

// 标准 CRC-32（多项式 0xEDB88320）
uint32_t crc32(const void* data, size_t len);

}  // namespace CrcUtil
