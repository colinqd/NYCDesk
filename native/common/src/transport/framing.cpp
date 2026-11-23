// TCP framing 实现。所有长度计算都在 std::size_t 上做，避免 u32 溢出后的隐式回绕。

#include "nycdesk/transport/framing.hpp"

#include <cstring>

namespace nycdesk {
namespace transport {
namespace {

// 4 字节小端长度前缀（手写而不是 memcpy + 端序宏：只此一处，直接写清楚）。
void WriteLength(std::uint32_t length, std::uint8_t* out) noexcept {
  out[0] = static_cast<std::uint8_t>(length & 0xFFu);
  out[1] = static_cast<std::uint8_t>((length >> 8) & 0xFFu);
  out[2] = static_cast<std::uint8_t>((length >> 16) & 0xFFu);
  out[3] = static_cast<std::uint8_t>((length >> 24) & 0xFFu);
}

std::uint32_t ReadLength(const std::uint8_t* in) noexcept {
  return static_cast<std::uint32_t>(in[0]) | (static_cast<std::uint32_t>(in[1]) << 8) |
         (static_cast<std::uint32_t>(in[2]) << 16) | (static_cast<std::uint32_t>(in[3]) << 24);
}

// 消费掉前 n 字节；只在"读指针已经占了大半缓冲"时才真正搬移，
// 否则每帧都 erase 头部会让粘包场景退化成 O(n^2)。
void Compact(std::vector<std::uint8_t>* buffer, std::size_t* read_pos, std::size_t* size) noexcept {
  if (*read_pos == 0) {
    return;
  }
  const std::size_t remaining = *size - *read_pos;
  if (remaining == 0) {
    buffer->clear();
    *read_pos = 0;
    *size = 0;
    return;
  }
  // 搬移条件：读指针超过一半，或剩余不足一帧的最小可能长度（4 字节）。
  if (*read_pos * 2 >= *size || remaining < kFrameHeaderBytes) {
    std::memmove(buffer->data(), buffer->data() + *read_pos, remaining);
    buffer->resize(remaining);
    *read_pos = 0;
    *size = remaining;
  }
}

}  // namespace

Status AppendFrame(ByteSpan payload, std::vector<std::uint8_t>* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  const std::size_t length = IsEmpty(payload) ? 0 : payload.size;
  if (length > static_cast<std::size_t>(kMaxMessageBytes)) {
    return Status::InvalidArgument;  // 超限：一字节都不写，避免半帧污染发送缓冲
  }
  const std::size_t base = out->size();
  out->resize(base + kFrameHeaderBytes + length);
  WriteLength(static_cast<std::uint32_t>(length), out->data() + base);
  if (length != 0) {
    std::memcpy(out->data() + base + kFrameHeaderBytes, payload.data, length);
  }
  return Status::Ok;
}

FrameReader::FrameReader(std::uint32_t max_message_bytes) noexcept
    : max_message_bytes_(max_message_bytes == 0 ? kMaxMessageBytes : max_message_bytes) {}

void FrameReader::Reset() noexcept {
  buffer_.clear();
  read_pos_ = 0;
  size_ = 0;
  broken_ = false;
}

Status FrameReader::Feed(ByteSpan chunk, std::vector<std::vector<std::uint8_t>>* frames) {
  if (frames == nullptr) {
    return Status::InvalidArgument;
  }
  if (broken_) {
    // 已经错位过：不再解析，也不再假装能恢复。调用方必须断开重连。
    return Status::InvalidArgument;
  }
  if (!IsEmpty(chunk)) {
    if (buffer_.size() < size_ + chunk.size) {
      buffer_.resize(size_ + chunk.size);
    }
    std::memcpy(buffer_.data() + size_, chunk.data, chunk.size);
    size_ += chunk.size;
  }

  while (true) {
    const std::size_t available = size_ - read_pos_;
    if (available < kFrameHeaderBytes) {
      break;
    }
    const std::uint32_t length = ReadLength(buffer_.data() + read_pos_);
    if (length > max_message_bytes_) {
      // 长度字段是垃圾：后续字节流已无法对齐，永久 broken。
      broken_ = true;
      buffer_.clear();
      read_pos_ = 0;
      size_ = 0;
      return Status::InvalidArgument;
    }
    const std::size_t need = kFrameHeaderBytes + static_cast<std::size_t>(length);
    if (available < need) {
      break;  // 半包：等下一批字节
    }
    frames->emplace_back(buffer_.begin() + static_cast<std::ptrdiff_t>(read_pos_ + kFrameHeaderBytes),
                         buffer_.begin() + static_cast<std::ptrdiff_t>(read_pos_ + need));
    read_pos_ += need;
    // 每抽出一帧就尝试压缩一次：粘包场景（一次 recv 三帧）不会把缓冲越撑越大。
    Compact(&buffer_, &read_pos_, &size_);
  }
  return Status::Ok;
}

}  // namespace transport
}  // namespace nycdesk
