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

Status SendEncodedFrame(transport::MessageSink& sink, const EncodedPacket& packet,
                        std::uint32_t frame_id, std::uint32_t timestamp_ms,
                        std::uint16_t display_id, std::uint8_t stream_id) {
  return SendMediaPacket(sink, transport::SendClass::Video, protocol::MediaKind::Video, packet,
                         frame_id, timestamp_ms, display_id, stream_id, 0);
}

Status SendMediaPacket(transport::MessageSink& sink, transport::SendClass cls,
                       protocol::MediaKind kind, const EncodedPacket& packet,
                       std::uint32_t frame_id, std::uint32_t timestamp_ms,
                       std::uint16_t display_id, std::uint8_t stream_id,
                       std::uint8_t duration_ms) {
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
    header.kind = static_cast<std::uint8_t>(kind);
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
    header.stream_id = stream_id;
    header.duration_ms = duration_ms;

    const std::array<std::uint8_t, protocol::kMediaHeaderSize> packed =
        protocol::PackMediaHeader(header);
    std::memcpy(wire.data(), packed.data(), protocol::kMediaHeaderSize);
    std::memcpy(wire.data() + protocol::kMediaHeaderSize, packet.data + offset, chunk);
    const ByteSpan span = MakeSpan(wire.data(), protocol::kMediaHeaderSize + chunk);

    // 走 MessageSink 而不是 Channel：会话层把它接在分级队列上（视频排在输入、音频与文件之后），
    // 单测接在通道上。以前这里只认识 Channel，于是视频绕过了分级队列 —— 发送队列的积压
    // 采样点永远是 0，拥塞证据长不出来（NYCD-129 实测）。
    Status sent = sink.Send(cls, span);
    for (int retry = 0; sent == Status::Busy && retry < kBusyRetries; ++retry) {
      std::this_thread::sleep_for(kBusyBackoff);
      sent = sink.Send(cls, span);
    }
    if (!IsOk(sent)) {
      return sent;
    }
  }
  return Status::Ok;
}

VideoReceiver::VideoReceiver() : assembler_(AssemblerConfig{}, clock_) {}

VideoRecvStats& VideoReceiver::StreamSlots(std::uint8_t stream_id) noexcept {
  if (stream_id >= kStreamSlots) {
    return stats_;  // 未知流号：组帧器会拒收，这里也不给它造账本
  }
  return stream_stats_[stream_id];
}

const VideoRecvStats& VideoReceiver::stream_stats(std::uint8_t stream_id) const noexcept {
  if (stream_id >= kStreamSlots) {
    return stats_;
  }
  return stream_stats_[stream_id];
}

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
    // 真丢只由**序号跳空**判定（2026-12-01 P0）：收到 12 号而上一帧是 9 号，中间两个
    // 才叫丢。空闲时没有后继帧，序号不跳 —— 于是静止桌面不产生任何 loss 事件，
    // 这正是"期望值从哪来"那个错误的根：期望值不能由本端时钟推，只有发送端的序号算数。
    if (have_last_frame_id_ && header.frame_id > last_frame_id_ + 1) {
      const std::uint32_t gap = header.frame_id - last_frame_id_ - 1;
      // 跳得离谱（重连后序号重新开始、或对端换了源）就当成不连续，不当成丢包：
      // 把 40000 记成"丢了 4 万帧"会让自适应把码率按到地板，而它其实只是重新计数。
      if (gap <= kMaxPlausibleGap) {
        stats_.lost += gap;
      }
    }
    last_frame_id_ = header.frame_id;
    have_last_frame_id_ = true;
  } else if (result.status == AssemblyStatus::Dropped) {
    ++stats_.dropped;
    if (header.stream_id < kStreamSlots) {
      ++stream_stats_[header.stream_id].dropped;  // 未知流没有归属，只记全量
    }
    if (result.reason == DropReason::NoData || result.reason == DropReason::Overflow ||
        result.reason == DropReason::TotalMismatch) {
      ++stats_.assemble_errors;
    }
  }
  // 四类丢弃计数直接搬组帧器那一份：组帧器是唯一真相，这里不另攒一份。
  // 上层要能一眼分清「链路把片丢了」还是「我们拒收了」，两者的处置方向完全不同。
  // 四类丢弃照搬组帧器那一份：组帧器是唯一真相，这里不另攒一份。全量与单路都搬，
  // 因为组帧器按流分了账（摄像头的一次超时不该显示成桌面丢帧）。
  const AssemblyDropCounters& drops = assembler_.drop_counters();
  stats_.dropped_overflow = drops.overflow;
  stats_.dropped_timeout = drops.timeout;
  stats_.dropped_mismatch = drops.mismatch;
  stats_.dropped_stream = drops.stream;
  // 五类口径（同一份组帧器计数，换了归口）：
  //   late_dropped —— 开始收了但没收完（静默超时 / 分片错配）：慢，不是丢；
  //   superseded   —— 在飞预算溢出：被更新的帧取代，本端主动丢的；
  //   dropped_stream 不进任何一类：那是别的流的数据，本来就不该收。
  stats_.late_dropped = drops.timeout + drops.mismatch;
  stats_.superseded = drops.overflow;
  for (std::size_t i = 0; i < kStreamSlots; ++i) {
    const AssemblyDropCounters& one = assembler_.drop_counters(static_cast<std::uint8_t>(i));
    stream_stats_[i].dropped_overflow = one.overflow;
    stream_stats_[i].dropped_timeout = one.timeout;
    stream_stats_[i].dropped_mismatch = one.mismatch;
    stream_stats_[i].dropped_stream = one.stream;
    // 单路口径也要有同样的五类归口，否则「开摄像头后桌面 late_dropped 变了」无从判断。
    stream_stats_[i].late_dropped = one.timeout + one.mismatch;
    stream_stats_[i].superseded = one.overflow;
  }
  return Status::Ok;
}

std::optional<KeyframeRequest> VideoReceiver::PollKeyframeRequest() {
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
  *header = frame->header;
  VideoRecvStats& stream = StreamSlots(header->stream_id);
  ++stats_.frames;
  stats_.bytes += assembled->size();
  ++stream.frames;
  stream.bytes += assembled->size();
  if (frame->keyframe) {
    ++stats_.keyframes;
    ++stream.keyframes;
  }
  return true;
}

}  // namespace media
}  // namespace nycdesk
