// 大端读写：传输层的三种字节序解码只写这一份。
//
// 为什么单独成文件：STUN（RFC 5389）与打洞探测头都是**大端**，而可靠流的头也是大端；
// 三个 TU 各写一套 ReadU32/WriteU32 的时候，改一处的符号/偏移就会让另一处静默错位 ——
// 而错位后的现象是"某个方向永远收不到包"，不是任何一条可读的报错。
//
// 实现统一在 nycdesk/common/endian.hpp（MP4 封装器、PNG 头、端口映射也按大端读写）；
// 这里只保留传输层沿用的 wire:: 名字，转发到同一份实现，不再各写一份移位表达式。

#ifndef NYCDESK_TRANSPORT_BE_WIRE_HPP_
#define NYCDESK_TRANSPORT_BE_WIRE_HPP_

#include <cstdint>

#include "nycdesk/common/endian.hpp"

namespace nycdesk {
namespace transport {
namespace wire {

inline std::uint16_t ReadU16(const std::uint8_t* data) { return ReadBe16(data); }

inline std::uint32_t ReadU32(const std::uint8_t* data) { return ReadBe32(data); }

inline std::uint64_t ReadU64(const std::uint8_t* data) { return ReadBe64(data); }

inline void WriteU16(std::uint8_t* data, std::uint16_t value) { WriteBe16(data, value); }

inline void WriteU32(std::uint8_t* data, std::uint32_t value) { WriteBe32(data, value); }

inline void WriteU64(std::uint8_t* data, std::uint64_t value) { WriteBe64(data, value); }

}  // namespace wire
}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_BE_WIRE_HPP_
