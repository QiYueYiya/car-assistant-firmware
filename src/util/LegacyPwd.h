#pragma once

#include <stddef.h>
#include <stdint.h>

#include "byd_config.h"

// Legacy 密钥密码校验：只接受 28 位十六进制蓝牙密码。
namespace LegacyPwd {

constexpr size_t kHexLen = BYD_LEGACY_PWD_HEX_LEN;
constexpr size_t kByteLen = BYD_LEGACY_PWD_LEN;

static_assert(kHexLen == 28 && kByteLen == 14, "legacy pwd must be 28 hex chars / 14 protocol bytes");

// 校验 28 位十六进制密码（大小写均可，结尾必须是 NUL），
// 解码得到的 14 个协议字节不能全为 0。
// why 非空时写入稳定错误标识：pwd_length_must_be_28 / pwd_not_hex / pwd_all_zero
bool validateHex28(const char* text, const char** why);

}  // namespace LegacyPwd
