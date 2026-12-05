// 大端读写：传输层的三种字节序解码只写这一份。
//
// 为什么单独成文件：STUN（RFC 5389）与打洞探测头都是**大端**，而可靠流的头也是大端；
// 三个 TU 各写一套 ReadU32/WriteU32 的时候，改一处的符号/偏移就会让另一处静默错位 ——
// 而错位后的现象是"某个方向永远收不到包"，不是任何一条可读的报错。

#ifndef NYCDESK_TRANSPORT_BE_WIRE_HPP_
#define NYCDESK_TRANSPORT_BE_WIRE_HPP_

#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace transport {
namespace wire {

inline std::uint16_t ReadU16(const std::uint8_t* data) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
}

inline std::uint32_t ReadU32(const std::uint8_t* data) {
  return (static_cast<std::uint32_t>(data[0]) << 24) | (static_cast<std::uint32_t>(data[1]) << 16) |
         (static_cast<std::uint32_t>(data[2]) << 8) | static_cast<std::uint32_t>(data[3]);
}

inline std::uint64_t ReadU64(const std::uint8_t* data) {
  return (static_cast<std::uint64_t>(ReadU32(data)) << 32) | static_cast<std::uint64_t>(ReadU32(data + 4));
}

inline void WriteU16(std::uint8_t* data, std::uint16_t value) {
  data[0] = static_cast<std::uint8_t>(value >> 8);
  data[1] = static_cast<std::uint8_t>(value & 0xFF);
}

inline void WriteU32(std::uint8_t* data, std::uint32_t value) {
  data[0] = static_cast<std::uint8_t>(value >> 24);
  data[1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  data[2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  data[3] = static_cast<std::uint8_t>(value & 0xFF);
}

inline void WriteU64(std::uint8_t* data, std::uint64_t value) {
  WriteU32(data, static_cast<std::uint32_t>(value >> 32));
  WriteU32(data + 4, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
}

}  // namespace wire
}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_BE_WIRE_HPP_
