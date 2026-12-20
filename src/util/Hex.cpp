#include "Hex.h"

#include <stdio.h>
#include <string.h>

namespace HexUtil {

static int hexNibble(char c)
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

bool parseHexBytes(const char* text, uint8_t* out, size_t cap, size_t* outLen)
{
  if (text == nullptr || outLen == nullptr) {
    return false;
  }
  if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
    text += 2;
  }
  const size_t len = strlen(text);
  if (len == 0 || (len % 2u) != 0) {
    return false;
  }
  const size_t bytes = len / 2u;
  if (bytes > cap) {
    return false;
  }
  for (size_t i = 0; i < bytes; ++i) {
    const int hi = hexNibble(text[i * 2u]);
    const int lo = hexNibble(text[i * 2u + 1u]);
    if (hi < 0 || lo < 0) {
      return false;
    }
    out[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  *outLen = bytes;
  return true;
}

bool parseMac(const char* text, uint8_t out[6])
{
  if (text == nullptr || out == nullptr) {
    return false;
  }
  char compact[13];
  size_t n = 0;
  const size_t len = strlen(text);
  if (len == 12u) {
    memcpy(compact, text, 12u);
    compact[12] = '\0';
    n = 12u;
  } else if (len == 17u) {
    for (size_t i = 0; i < len; ++i) {
      const char c = text[i];
      if ((i % 3u) == 2u) {
        if (c != ':' && c != '-') {
          return false;
        }
        continue;
      }
      if ((c == ':' || c == '-')) {
        return false;
      }
      compact[n++] = c;
    }
    compact[12] = '\0';
    if (n != 12u) {
      return false;
    }
  } else {
    return false;
  }
  size_t bytes = 0;
  return parseHexBytes(compact, out, 6, &bytes) && bytes == 6;
}

void formatMacMasked(const uint8_t mac[6], char* out, size_t outCap)
{
  if (out == nullptr || outCap == 0) {
    return;
  }
  snprintf(out, outCap, "%02X:%02X:%02X:**:**:**", mac[0], mac[1], mac[2]);
}

}  // namespace HexUtil
