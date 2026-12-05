// IPv4 的点分十进制解析：候选归类（竞速）与端口映射（WAN IP 判定）共用同一份实现。
//
// 为什么单独成头文件：这三个地方曾经各写了一份"严格解析"（lan_address.hpp / 候选竞速 /
// 端口映射），而 dup 门禁量到的就是这种"同一段判据抄三遍"。解析口径只要有一个字不同
// （容忍前导零、容忍 >255、容忍三段），同一串地址在两个环节就会被判成两种东西 ——
// 而受害者是"连不上"的用户，不是编译器。
//
// 严格：不接受前导空格、+ 号、前导零以外的任何装饰；段数必须 4；每段 0..255。
// 用 C++17 标准库，MinGW / MSVC / GCC 三方零告警。

#ifndef NYCDESK_NET_IPV4_HPP_
#define NYCDESK_NET_IPV4_HPP_

#include <cstddef>
#include <string_view>

namespace nycdesk {
namespace net {

inline bool ParseIpv4Dotted(std::string_view text, unsigned char octets[4]) {
  if (text.empty() || text.size() > 15) {
    return false;
  }
  unsigned values[4] = {0, 0, 0, 0};
  int count = 0;
  std::size_t start = 0;
  for (std::size_t index = 0; index <= text.size(); ++index) {
    if (index != text.size() && text[index] != '.') {
      continue;
    }
    if (count >= 4 || index == start || index - start > 3) {
      return false;
    }
    unsigned value = 0;
    for (std::size_t digit = start; digit < index; ++digit) {
      if (text[digit] < '0' || text[digit] > '9') {
        return false;
      }
      value = value * 10 + static_cast<unsigned>(text[digit] - '0');
    }
    if (value > 255) {
      return false;
    }
    values[count++] = value;
    start = index + 1;
  }
  if (count != 4) {
    return false;
  }
  for (int index = 0; index < 4; ++index) {
    octets[index] = static_cast<unsigned char>(values[index]);
  }
  return true;
}

}  // namespace net
}  // namespace nycdesk

#endif  // NYCDESK_NET_IPV4_HPP_
