#pragma once

#include <stddef.h>
#include <stdint.h>

namespace HexUtil {

// 解析十六进制字节串（偶数长度，允许 0x 前缀）；字节数超过 cap 或格式非法返回 false
bool parseHexBytes(const char* text, uint8_t* out, size_t cap, size_t* outLen);

// 解析 MAC：AA:BB:CC:DD:EE:FF、AA-BB-... 或 12 位连续十六进制
bool parseMac(const char* text, uint8_t out[6]);

// 掩码格式：AA:BB:CC:**:**:**
void formatMacMasked(const uint8_t mac[6], char* out, size_t outCap);

}  // namespace HexUtil
