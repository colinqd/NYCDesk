// NYCDesk common 字节视图：区分「借用」与「拥有」。
//
// 为什么要两套：
//   * ByteSpan 是**借用**（不拷贝、不延长生命周期），用于 Inspect/OnPacket 这类热路径；
//   * Bytes    是**拥有**（std::vector），用于 TakeFrame 这类产出物。
// 混用会出悬垂指针，所以类型上就分开。

#ifndef NYCDESK_COMMON_BYTES_HPP_
#define NYCDESK_COMMON_BYTES_HPP_

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nycdesk {

// 只读字节视图（借用，生命周期由调用方保证）。
struct ByteSpan {
  const std::uint8_t* data{nullptr};
  std::size_t size{0};
};

inline constexpr bool IsEmpty(ByteSpan span) noexcept { return span.data == nullptr || span.size == 0; }

inline ByteSpan MakeSpan(const std::uint8_t* data, std::size_t size) noexcept {
  if (data == nullptr) {
    return ByteSpan{};
  }
  return ByteSpan{data, size};
}

// 拥有型字节缓冲。
struct Bytes {
  std::vector<std::uint8_t> buf;
};

inline ByteSpan AsSpan(const Bytes& bytes) noexcept { return MakeSpan(bytes.buf.data(), bytes.buf.size()); }

inline Bytes FromSpan(ByteSpan span) {
  if (IsEmpty(span)) {
    return Bytes{};
  }
  return Bytes{std::vector<std::uint8_t>(span.data, span.data + span.size)};
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_BYTES_HPP_
