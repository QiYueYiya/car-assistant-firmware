#pragma once

#include <stddef.h>
#include <stdint.h>

// RPA（可解析私有地址）与 IRK 匹配（纯 C++，自带 AES-128-ECB，可在主机端测试）。
// 字节序约定：
// - rpaLe：蓝牙控制器/NimBLE 的 6 字节小端地址（rpaLe[5] 高 2 位为 01）
// - irkLe：NimBLE 存储的小端 IRK；加密密钥使用其反转后的大端顺序
namespace RpaMatch {

// AES-128-ECB 单块加密（16 字节密钥与输入输出，按字节顺序直接作为 FIPS-197 状态）
void aes128EcbEncrypt(const uint8_t keyBe[16], const uint8_t in[16], uint8_t out[16]);

// 预展开的 IRK AES-128 密钥轮（176 字节）；绑定变更时计算一次，匹配热路径复用
struct IrkSchedule {
  uint8_t roundKeys[176] = {};
};

// 由 NimBLE 小端 IRK 生成预展开密钥轮
void prepareIrkSchedule(const uint8_t irkLe[16], IrkSchedule* out);

// 使用预展开密钥轮判断 RPA 是否由该 IRK 生成
bool rpaMatchesSchedule(const uint8_t rpaLe[6], const IrkSchedule& schedule);

// 判断 RPA 是否由 IRK 生成（蓝牙核心规范：hash = e(IRK', prand) 取低 3 字节）
bool rpaMatchesIrk(const uint8_t rpaLe[6], const uint8_t irkLe[16]);

}  // namespace RpaMatch
