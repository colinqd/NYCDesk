#include "nycdesk/platform/utf16_hex.hpp"

namespace nycdesk {
namespace platform {

namespace {

constexpr char kHexDigits[] = "0123456789abcdef";

int HexValue(char c) noexcept {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  return -1;
}

}  // namespace

std::size_t EncodeUtf16AsHex(const char16_t* text, std::size_t text_chars, char* out,
                             std::size_t out_bytes) noexcept {
  if (out == nullptr || out_bytes == 0) {
    return 0;
  }
  std::size_t used = 0;
  for (std::size_t i = 0; i < text_chars && text != nullptr && text[i] != 0; ++i) {
    if (used + 4 >= out_bytes) {
      break;
    }
    const std::uint16_t unit = static_cast<std::uint16_t>(text[i]);
    out[used] = kHexDigits[(unit >> 12) & 0xF];
    out[used + 1] = kHexDigits[(unit >> 8) & 0xF];
    out[used + 2] = kHexDigits[(unit >> 4) & 0xF];
    out[used + 3] = kHexDigits[unit & 0xF];
    used += 4;
  }
  out[used] = '\0';
  return used;
}

bool DecodeUtf16FromHex(const char* hex, char16_t* out, std::size_t out_chars) noexcept {
  if (hex == nullptr || out == nullptr || out_chars == 0) {
    return false;
  }
  std::size_t length = 0;
  while (hex[length] != '\0') {
    ++length;
  }
  if (length % 4 != 0 || length / 4 + 1 > out_chars) {
    return false;
  }
  for (std::size_t i = 0; i < length / 4; ++i) {
    std::uint16_t unit = 0;
    for (std::size_t digit = 0; digit < 4; ++digit) {
      const int value = HexValue(hex[i * 4 + digit]);
      if (value < 0) {
        return false;
      }
      unit = static_cast<std::uint16_t>(unit * 16 + static_cast<std::uint16_t>(value));
    }
    out[i] = static_cast<char16_t>(unit);
  }
  out[length / 4] = 0;
  return true;
}

}  // namespace platform
}  // namespace nycdesk
