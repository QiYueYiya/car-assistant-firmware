#include "Str.h"

namespace StrUtil {

static char toLowerAscii(char c)
{
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool equalsIgnoreCase(const char* a, const char* b)
{
  if (a == nullptr || b == nullptr) {
    return a == b;
  }
  while (*a != '\0' && *b != '\0') {
    if (toLowerAscii(*a) != toLowerAscii(*b)) {
      return false;
    }
    ++a;
    ++b;
  }
  return *a == '\0' && *b == '\0';
}

bool parseU32Decimal(const char* text, uint32_t* out)
{
  if (text == nullptr || out == nullptr || *text == '\0') {
    return false;
  }
  uint64_t value = 0;
  for (const char* p = text; *p != '\0'; ++p) {
    if (*p < '0' || *p > '9') {
      return false;
    }
    value = value * 10u + static_cast<uint64_t>(*p - '0');
    if (value > 0xFFFFFFFFull) {
      return false;
    }
  }
  *out = static_cast<uint32_t>(value);
  return true;
}

bool parseI32Decimal(const char* text, int32_t* out)
{
  if (text == nullptr || out == nullptr || *text == '\0') {
    return false;
  }
  bool negative = false;
  const char* p = text;
  if (*p == '-') {
    negative = true;
    ++p;
  }
  if (*p == '\0') {
    return false;
  }
  uint64_t value = 0;
  const uint64_t limit = negative ? 2147483648ull : 2147483647ull;
  for (; *p != '\0'; ++p) {
    if (*p < '0' || *p > '9') {
      return false;
    }
    value = value * 10u + static_cast<uint64_t>(*p - '0');
    if (value > limit) {
      return false;
    }
  }
  *out = negative ? static_cast<int32_t>(-static_cast<int64_t>(value))
                  : static_cast<int32_t>(value);
  return true;
}

}  // namespace StrUtil
