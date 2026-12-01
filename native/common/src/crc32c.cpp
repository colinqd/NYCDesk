// CRC32C 查表实现。设计取舍见头文件。

#include "nycdesk/common/crc32c.hpp"

#include <array>

namespace nycdesk {
namespace {

// 反转多项式（Castagnoli）。表的构建只做一次：这是唯一一份"常量"，重复三份没有意义。
constexpr std::uint32_t kCrc32cPolynomialReversed = 0x82F63B78u;

const std::array<std::uint32_t, 256>& Crc32cTable() {
  static const std::array<std::uint32_t, 256> table = [] {
    std::array<std::uint32_t, 256> built{};
    for (std::uint32_t index = 0; index < 256; ++index) {
      std::uint32_t value = index;
      for (int bit = 0; bit < 8; ++bit) {
        value = (value & 1u) != 0 ? (value >> 1) ^ kCrc32cPolynomialReversed : value >> 1;
      }
      built[index] = value;
    }
    return built;
  }();
  return table;
}

}  // namespace

std::uint32_t Crc32c(ByteSpan data) noexcept {
  const std::array<std::uint32_t, 256>& table = Crc32cTable();
  std::uint32_t state = 0xFFFFFFFFu;
  for (std::size_t index = 0; index < data.size; ++index) {
    state = (state >> 8) ^ table[(state ^ data.data[index]) & 0xFFu];
  }
  return state ^ 0xFFFFFFFFu;
}

}  // namespace nycdesk
