// 十六进制与 ASCII 大小写折叠：pin、指纹、密钥摘要这类「两端必须逐字节一致」的字符串口径。
//
// 为什么收在一处：pin 比对失败在现场看起来像「证书换了」或「设备身份变了」，而真实原因
// 常常只是一端产大写、另一端产小写。格式差异只有把口径收成一份实现才不会再犯。

#ifndef NYCDESK_COMMON_HEX_HPP_
#define NYCDESK_COMMON_HEX_HPP_

#include <cstddef>
#include <string>
#include <string_view>

#include "nycdesk/common/bytes.hpp"

namespace nycdesk {

// 小写十六进制，无分隔符。输出长度恒为输入字节数的两倍。
inline std::string HexLower(ByteSpan bytes) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size * 2u);
  for (std::size_t index = 0; index < bytes.size; ++index) {
    const std::uint8_t byte = bytes.data[index];
    out.push_back(kDigits[byte >> 4]);
    out.push_back(kDigits[byte & 0x0F]);
  }
  return out;
}

// 单个十六进制字符 → 0..15，非法字符返回 -1。
// 收在这里的理由与 HexLower 相同：解码端（大整数解析、摘要比对）各写一份「a-f 还是 A-F」
// 时，一处接受大写一处不接受的表现是「同一串指纹一端认、一端不认」。
inline int HexDigit(char character) {
  if (character >= '0' && character <= '9') {
    return character - '0';
  }
  if (character >= 'a' && character <= 'f') {
    return character - 'a' + 10;
  }
  if (character >= 'A' && character <= 'F') {
    return character - 'A' + 10;
  }
  return -1;
}

// 恰好 64 位十六进制（SPKI SHA-256 pin 的唯一合法形状）。空串/短串/非十六进制一律拒绝：
// `--tls-client-pin ""` 曾把双向认证静默关掉（NYCD-351 N-04），这个判据必须在参数解析期
// 就用，不能只留在握手时（那时已经是「配好了但每条连接都失败」）。
inline bool IsSha256PinHex(std::string_view text) {
  if (text.size() != 64) {
    return false;
  }
  for (const char character : text) {
    if (HexDigit(character) < 0) {
      return false;
    }
  }
  return true;
}

// 只折叠 A-F。pin 里除了十六进制没有别的字母，因此不用 std::tolower ——
// 它受 locale 影响，而「同一串 pin 在不同 locale 下不相等」是最难复现的一类失败。
inline std::string LowercaseAscii(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char character : text) {
    out.push_back(character >= 'A' && character <= 'F' ? static_cast<char>(character - 'A' + 'a')
                                                       : character);
  }
  return out;
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_HEX_HPP_
