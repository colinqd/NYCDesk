// 大端读写（网络字节序）：MP4 盒子、PNG IHDR、PCP/NAT-PMP 报文与传输层报文都按大端写字段。
// 共用一份实现，避免各文件各写一遍移位表达式（dup 门禁会把它算成重复代码）。

#ifndef NYCDESK_COMMON_ENDIAN_HPP_
#define NYCDESK_COMMON_ENDIAN_HPP_

#include <cstdint>

namespace nycdesk {

inline std::uint16_t ReadBe16(const std::uint8_t* data) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
}

inline std::uint32_t ReadBe32(const std::uint8_t* data) {
  return (static_cast<std::uint32_t>(data[0]) << 24) |
         (static_cast<std::uint32_t>(data[1]) << 16) |
         (static_cast<std::uint32_t>(data[2]) << 8) |
         static_cast<std::uint32_t>(data[3]);
}

inline std::uint64_t ReadBe64(const std::uint8_t* data) {
  return (static_cast<std::uint64_t>(ReadBe32(data)) << 32) |
         static_cast<std::uint64_t>(ReadBe32(data + 4));
}

inline void WriteBe16(std::uint8_t* data, std::uint16_t value) {
  data[0] = static_cast<std::uint8_t>(value >> 8);
  data[1] = static_cast<std::uint8_t>(value & 0xFF);
}

inline void WriteBe32(std::uint8_t* data, std::uint32_t value) {
  data[0] = static_cast<std::uint8_t>(value >> 24);
  data[1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  data[2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  data[3] = static_cast<std::uint8_t>(value & 0xFF);
}

inline void WriteBe64(std::uint8_t* data, std::uint64_t value) {
  WriteBe32(data, static_cast<std::uint32_t>(value >> 32));
  WriteBe32(data + 4, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_ENDIAN_HPP_
