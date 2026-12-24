// 大端读取（网络字节序）：PCP/NAT-PMP 报文与 PNG IHDR 都按大端写 32 位字段。
// 共用一份实现，避免各文件各写一遍移位表达式（dup 门禁会把它算成重复代码）。

#ifndef NYCDESK_COMMON_ENDIAN_HPP_
#define NYCDESK_COMMON_ENDIAN_HPP_

#include <cstdint>

namespace nycdesk {

inline std::uint32_t ReadBe32(const std::uint8_t* data) {
  return (static_cast<std::uint32_t>(data[0]) << 24) |
         (static_cast<std::uint32_t>(data[1]) << 16) |
         (static_cast<std::uint32_t>(data[2]) << 8) |
         static_cast<std::uint32_t>(data[3]);
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_ENDIAN_HPP_
