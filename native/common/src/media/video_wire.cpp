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

// 组帧上限必须按**最大帧**而不是默认值来定：
// FrameAssembler 的默认 64 片 × 1200B = 76.8KB，只够合成图这种可预测内容；
// 真实桌面 1080p 的首个 IDR 常在 100–300KB（8Mbps、2s GOP 理论上限约 2MB），
// 用默认值会把关键帧整帧判 Overflow 丢掉 —— 之后所有 P 帧都没有参考，
// 解码器一帧也出不来（现象：frames=0、decode_errors=0、assemble_errors 暴涨）。
// 2048 片 ≈ 2.4MB，覆盖 1080p/8Mbps/2s GOP 的上限，同时仍是防超大帧的硬边界。
AssemblerConfig MakeAssemblerConfig() {
  AssemblerConfig config;
  config.max_fragments = 2048;
  return config;
}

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

VideoReceiver::VideoReceiver() : assembler_(MakeAssemblerConfig(), clock_) {}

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
