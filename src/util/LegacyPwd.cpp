#include "LegacyPwd.h"

namespace LegacyPwd {

namespace {

int hexNibble(char c)
{
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

}  // namespace

bool validateHex28(const char* text, const char** why)
{
  if (text == nullptr) {
    if (why != nullptr) *why = "pwd_length_must_be_28";
    return false;
  }
  size_t len = 0;
  while (len <= kHexLen && text[len] != '\0') {
    ++len;
  }
  if (len != kHexLen) {
    if (why != nullptr) *why = "pwd_length_must_be_28";
    return false;
  }
  for (size_t i = 0; i < kHexLen; ++i) {
    if (hexNibble(text[i]) < 0) {
      if (why != nullptr) *why = "pwd_not_hex";
      return false;
    }
  }
  bool allZero = true;
  for (size_t i = 0; i < kByteLen; ++i) {
    const int hi = hexNibble(text[2 * i]);
    const int lo = hexNibble(text[2 * i + 1]);
    if (((hi << 4) | lo) != 0) {
      allZero = false;
      break;
    }
  }
  if (allZero) {
    if (why != nullptr) *why = "pwd_all_zero";
    return false;
  }
  return true;
}

}  // namespace LegacyPwd
