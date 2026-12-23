// 小端整数的逐字节读写（**不是**对外接口，只在 src/ 内被两个 TU 用）。
//
// 为什么要有这个头：`PushU16`/`PushU32`/`ReadU16`/`ReadU32` 原先在 auto_unlock.cpp
// 与 protocol.cpp 各有一份完全相同的实现 —— 同一段「按小端逐字节写」的代码有两份，
// 改一处漏一处就会出现「同一个字段在两条路径上编码不同」，而这类不一致在解码端
// 表现为「读错位置」，排障时最难定位。门禁（tools/ci/dupcheck.py）也会把它算成重复代码。
//
// 为什么不放进 win_detail.hpp：那个头拉 `windows.h`，而这两个 TU 是纯逻辑
// （MinGW/MSVC 同一份，不碰平台 API），不该被平台头污染。

#ifndef NYCDESK_UNLOCK_LE_BYTES_HPP_
#define NYCDESK_UNLOCK_LE_BYTES_HPP_

#include <cstdint>
#include <vector>

namespace nycdesk {
namespace unlock {
namespace detail {

inline void PushU16(std::vector<std::uint8_t>* out, std::uint16_t value) {
  out->push_back(static_cast<std::uint8_t>(value & 0xFF));
  out->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}

inline void PushU32(std::vector<std::uint8_t>* out, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    out->push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
  }
}

inline void PushU64(std::vector<std::uint8_t>* out, std::uint64_t value) {
  for (int shift = 0; shift < 64; shift += 8) {
    out->push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
  }
}

inline std::uint16_t ReadU16(const std::uint8_t* data) {
  return static_cast<std::uint16_t>(data[0] | (static_cast<std::uint16_t>(data[1]) << 8));
}

inline std::uint32_t ReadU32(const std::uint8_t* data) {
  return static_cast<std::uint32_t>(data[0]) | (static_cast<std::uint32_t>(data[1]) << 8) |
         (static_cast<std::uint32_t>(data[2]) << 16) | (static_cast<std::uint32_t>(data[3]) << 24);
}

inline std::uint64_t ReadU64(const std::uint8_t* data) {
  std::uint64_t value = 0;
  for (int index = 7; index >= 0; --index) {
    value = (value << 8) | data[index];
  }
  return value;
}

}  // namespace detail
}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_LE_BYTES_HPP_
