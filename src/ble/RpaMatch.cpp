#include "RpaMatch.h"

#include <string.h>

namespace RpaMatch {

namespace {

const uint8_t kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

const uint8_t kRcon[10] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

uint8_t xtime(uint8_t value)
{
  return static_cast<uint8_t>((value << 1) ^ ((value & 0x80u) ? 0x1bu : 0x00u));
}

void addRoundKey(uint8_t state[16], const uint8_t* roundKey)
{
  for (size_t i = 0; i < 16; ++i) {
    state[i] ^= roundKey[i];
  }
}

void subBytes(uint8_t state[16])
{
  for (size_t i = 0; i < 16; ++i) {
    state[i] = kSbox[state[i]];
  }
}

void shiftRows(uint8_t state[16])
{
  uint8_t copy[16];
  memcpy(copy, state, 16);
  for (size_t r = 0; r < 4; ++r) {
    for (size_t c = 0; c < 4; ++c) {
      state[r + 4 * c] = copy[r + 4 * ((c + r) % 4)];
    }
  }
}

void mixColumns(uint8_t state[16])
{
  for (size_t c = 0; c < 4; ++c) {
    uint8_t* col = state + 4 * c;
    const uint8_t a0 = col[0];
    const uint8_t a1 = col[1];
    const uint8_t a2 = col[2];
    const uint8_t a3 = col[3];
    const uint8_t t = static_cast<uint8_t>(a0 ^ a1 ^ a2 ^ a3);
    col[0] = static_cast<uint8_t>(a0 ^ t ^ xtime(static_cast<uint8_t>(a0 ^ a1)));
    col[1] = static_cast<uint8_t>(a1 ^ t ^ xtime(static_cast<uint8_t>(a1 ^ a2)));
    col[2] = static_cast<uint8_t>(a2 ^ t ^ xtime(static_cast<uint8_t>(a2 ^ a3)));
    col[3] = static_cast<uint8_t>(a3 ^ t ^ xtime(static_cast<uint8_t>(a3 ^ a0)));
  }
}

void expandKey(const uint8_t key[16], uint8_t roundKeys[176])
{
  memcpy(roundKeys, key, 16);
  for (size_t word = 4; word < 44; ++word) {
    uint8_t temp[4];
    memcpy(temp, roundKeys + 4 * (word - 1), 4);
    if (word % 4 == 0) {
      const uint8_t first = temp[0];
      temp[0] = static_cast<uint8_t>(kSbox[temp[1]] ^ kRcon[word / 4 - 1]);
      temp[1] = kSbox[temp[2]];
      temp[2] = kSbox[temp[3]];
      temp[3] = kSbox[first];
    }
    for (size_t i = 0; i < 4; ++i) {
      roundKeys[4 * word + i] = static_cast<uint8_t>(roundKeys[4 * (word - 4) + i] ^ temp[i]);
    }
  }
}

void encryptWithSchedule(const uint8_t roundKeys[176], const uint8_t in[16], uint8_t out[16])
{
  uint8_t state[16];
  memcpy(state, in, 16);
  addRoundKey(state, roundKeys);
  for (size_t round = 1; round < 10; ++round) {
    subBytes(state);
    shiftRows(state);
    mixColumns(state);
    addRoundKey(state, roundKeys + 16 * round);
  }
  subBytes(state);
  shiftRows(state);
  addRoundKey(state, roundKeys + 160);
  memcpy(out, state, 16);
  memset(state, 0, sizeof(state));
}

}  // namespace

void aes128EcbEncrypt(const uint8_t keyBe[16], const uint8_t in[16], uint8_t out[16])
{
  if (keyBe == nullptr || in == nullptr || out == nullptr) {
    return;
  }
  uint8_t roundKeys[176];
  expandKey(keyBe, roundKeys);
  encryptWithSchedule(roundKeys, in, out);
  memset(roundKeys, 0, sizeof(roundKeys));
}

void prepareIrkSchedule(const uint8_t irkLe[16], IrkSchedule* out)
{
  if (irkLe == nullptr || out == nullptr) {
    return;
  }
  uint8_t keyBe[16];
  for (size_t i = 0; i < 16; ++i) {
    keyBe[i] = irkLe[15 - i];
  }
  expandKey(keyBe, out->roundKeys);
  memset(keyBe, 0, sizeof(keyBe));
}

bool rpaMatchesSchedule(const uint8_t rpaLe[6], const IrkSchedule& schedule)
{
  if (rpaLe == nullptr) {
    return false;
  }
  // 可解析私有地址高 2 位必须为 01
  if ((rpaLe[5] & 0xC0u) != 0x40u) {
    return false;
  }
  uint8_t plain[16] = {};
  plain[13] = rpaLe[5];
  plain[14] = rpaLe[4];
  plain[15] = rpaLe[3];
  uint8_t cipher[16] = {};
  encryptWithSchedule(schedule.roundKeys, plain, cipher);
  const bool matched = cipher[13] == rpaLe[2] && cipher[14] == rpaLe[1] && cipher[15] == rpaLe[0];
  memset(plain, 0, sizeof(plain));
  memset(cipher, 0, sizeof(cipher));
  return matched;
}

bool rpaMatchesIrk(const uint8_t rpaLe[6], const uint8_t irkLe[16])
{
  if (rpaLe == nullptr || irkLe == nullptr) {
    return false;
  }
  if ((rpaLe[5] & 0xC0u) != 0x40u) {
    return false;
  }
  uint8_t keyBe[16];
  for (size_t i = 0; i < 16; ++i) {
    keyBe[i] = irkLe[15 - i];
  }
  uint8_t plain[16] = {};
  plain[13] = rpaLe[5];
  plain[14] = rpaLe[4];
  plain[15] = rpaLe[3];
  uint8_t cipher[16] = {};
  aes128EcbEncrypt(keyBe, plain, cipher);
  const bool matched = cipher[13] == rpaLe[2] && cipher[14] == rpaLe[1] && cipher[15] == rpaLe[0];
  memset(keyBe, 0, sizeof(keyBe));
  memset(plain, 0, sizeof(plain));
  memset(cipher, 0, sizeof(cipher));
  return matched;
}

}  // namespace RpaMatch
