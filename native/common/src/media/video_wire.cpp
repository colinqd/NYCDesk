// 视频媒体包收发实现：分片、发往通道、组帧计数。

#include "nycdesk/media/video_wire.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <thread>

namespace nycdesk {
namespace media {
namespace {

constexpr std::uint16_t FlagBit(protocol::MediaFlags flag) noexcept {
  return static_cast<std::uint16_t>(1u << static_cast<unsigned>(flag));
}

// Busy 的有限重试次数与间隔：次数刻意很小 —— 30fps 下卡在一条包上超过几毫秒
// 就已经该丢帧了，无限重试只会把发送端拖成延迟累积。
constexpr int kBusyRetries = 5;
constexpr std::chrono::milliseconds kBusyBackoff{1};

// 组帧上限不再在媒体路径上单独调大：FrameAssembler 的默认配置已按**帧长上限推导**
// 分片上限（2MiB / 1200B = 1748 片，见 frame_assembler.hpp 的 AssemblerConfig），
// 真实关键帧实测 141 片 / 约 169KB（NYCD-61 2026-11-29 抓包）有 12 倍余量。
// 这里曾经写死 max_fragments = 2048 来救 1080p 首个 IDR，而默认值仍是 64 ——
// 同一个事实两处口径，谁改谁不知道，正是「默认值对真实路径不成立」的典型。

}  // namespace

bool LooksLikeMediaPacket(ByteSpan bytes) noexcept {
  return bytes.data != nullptr && bytes.size >= protocol::kMediaHeaderSize &&
         bytes.data[0] != static_cast<std::uint8_t>('{') &&
         bytes.data[0] == static_cast<std::uint8_t>(protocol::kProtocolVersion);
}

Status SendEncodedFrame(transport::Channel& channel, const EncodedPacket& packet,
                        std::uint32_t frame_id, std::uint32_t timestamp_ms,
                        std::uint16_t display_id) {
  if (packet.data == nullptr || packet.size == 0) {
    return Status::InvalidArgument;
  }
  const std::size_t total =
      (packet.size + protocol::kMaxFragmentPayload - 1u) / protocol::kMaxFragmentPayload;
  if (total == 0 || total > 0xFFFFu) {
    return Status::InvalidArgument;
  }

  std::vector<std::uint8_t> wire(protocol::kMediaHeaderSize + protocol::kMaxFragmentPayload);
  for (std::size_t index = 0; index < total; ++index) {
    const std::size_t offset = index * protocol::kMaxFragmentPayload;
    const std::size_t chunk =
        std::min<std::size_t>(protocol::kMaxFragmentPayload, packet.size - offset);

    protocol::MediaHeader header{};
    header.version = static_cast<std::uint8_t>(protocol::kProtocolVersion);
    header.kind = static_cast<std::uint8_t>(protocol::MediaKind::Video);
    std::uint16_t flags = 0;
    if (packet.keyframe) {
      flags = static_cast<std::uint16_t>(flags | FlagBit(protocol::MediaFlags::Keyframe));
    }
    if (index + 1 == total) {
      flags = static_cast<std::uint16_t>(flags | FlagBit(protocol::MediaFlags::EndOfFrame));
    }
    header.flags = flags;
    header.frame_id = frame_id;
    header.frag_index = static_cast<std::uint16_t>(index);
    header.frag_total = static_cast<std::uint16_t>(total);
    header.timestamp_ms = timestamp_ms;
    header.display_id = display_id;

    const std::array<std::uint8_t, protocol::kMediaHeaderSize> packed =
        protocol::PackMediaHeader(header);
    std::memcpy(wire.data(), packed.data(), protocol::kMediaHeaderSize);
    std::memcpy(wire.data() + protocol::kMediaHeaderSize, packet.data + offset, chunk);
    const ByteSpan span = MakeSpan(wire.data(), protocol::kMediaHeaderSize + chunk);

    Status sent = channel.SendMessage(span);
    for (int retry = 0; sent == Status::Busy && retry < kBusyRetries; ++retry) {
      std::this_thread::sleep_for(kBusyBackoff);
      sent = channel.SendMessage(span);
    }
    if (!IsOk(sent)) {
      return sent;
    }
  }
  return Status::Ok;
}

VideoReceiver::VideoReceiver() : assembler_(AssemblerConfig{}, clock_) {}

Status VideoReceiver::Push(ByteSpan packet) {
  if (!LooksLikeMediaPacket(packet)) {
    return Status::InvalidArgument;
  }
  protocol::MediaHeader header{};
  if (!protocol::UnpackMediaHeader(packet.data, packet.size, &header)) {
    ++stats_.assemble_errors;
    return Status::InvalidArgument;
  }
  const ByteSpan payload =
      MakeSpan(packet.data + protocol::kMediaHeaderSize, packet.size - protocol::kMediaHeaderSize);
  const AssemblyResult result = assembler_.OnPacket(header, payload);
  if (result.status == AssemblyStatus::Complete) {
    completed_header_ = header;
  } else if (result.status == AssemblyStatus::Dropped) {
    ++stats_.dropped;
    if (result.reason == DropReason::NoData || result.reason == DropReason::Overflow ||
        result.reason == DropReason::TotalMismatch) {
      ++stats_.assemble_errors;
    }
  }
  // 四类丢弃计数直接搬组帧器那一份：组帧器是唯一真相，这里不另攒一份。
  // 上层要能一眼分清「链路把片丢了」还是「我们拒收了」，两者的处置方向完全不同。
  const AssemblyDropCounters& drops = assembler_.drop_counters();
  stats_.dropped_overflow = drops.overflow;
  stats_.dropped_timeout = drops.timeout;
  stats_.dropped_mismatch = drops.mismatch;
  stats_.dropped_stream = drops.stream;
  return Status::Ok;
}

std::optional<std::uint32_t> VideoReceiver::PollKeyframeRequest() {
  return assembler_.PollKeyframeRequest();
}

bool VideoReceiver::TakeFrame(std::vector<std::uint8_t>* assembled, protocol::MediaHeader* header) {
  if (assembled == nullptr || header == nullptr) {
    return false;
  }
  std::optional<AssembledFrame> frame = assembler_.TakeFrame();
  if (!frame.has_value()) {
    return false;
  }
  *assembled = std::move(frame->payload);
  *header = completed_header_;
  ++stats_.frames;
  stats_.bytes += assembled->size();
  if (frame->keyframe) {
    ++stats_.keyframes;
  }
  return true;
}

}  // namespace media
}  // namespace nycdesk
