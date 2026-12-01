// video_wire 单测：包判别、分片头、发送 → 组帧的回环。
//
// 不引入 socket：用一个记录型 Channel 把 SendEncodedFrame 的输出原样收集，
// 再喂给 VideoReceiver —— 这正好覆盖「发出去的字节能被自己收回来」这一层。

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/video_wire.hpp"
#include "recording_channel.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::media::EncodedPacket;
using nycdesk::media::LooksLikeMediaPacket;
using nycdesk::media::SendEncodedFrame;
using nycdesk::media::VideoReceiver;
using nycdesk::protocol::kMediaHeaderSize;
using nycdesk::protocol::MediaFlags;
using nycdesk::protocol::MediaHeader;
using nycdesk::protocol::MediaKind;
using nycdesk::protocol::PackMediaHeader;
using nycdesk::protocol::UnpackMediaHeader;

std::uint16_t FlagBit(MediaFlags flag) {
  return static_cast<std::uint16_t>(1u << static_cast<unsigned>(flag));
}

}  // namespace

TEST(video_wire_packet_detection) {
  // JSON 控制面（首字节 '{'）绝不能进媒体路径。
  const char json[] = "{\"code\":\"bye\"}";
  CHECK(!LooksLikeMediaPacket(MakeSpan(reinterpret_cast<const std::uint8_t*>(json), sizeof(json) - 1)));

  // 恰好 20 字节且首字节 = kProtocolVersion：是媒体包。
  std::vector<std::uint8_t> header_only(kMediaHeaderSize, 0);
  header_only[0] = static_cast<std::uint8_t>(nycdesk::protocol::kProtocolVersion);
  CHECK(LooksLikeMediaPacket(MakeSpan(header_only.data(), header_only.size())));

  // 少一字节就不足以容纳 MediaHeader。
  CHECK(!LooksLikeMediaPacket(MakeSpan(header_only.data(), header_only.size() - 1)));

  // 首字节不是 kProtocolVersion（版本不符）也不算。
  header_only[0] = static_cast<std::uint8_t>(nycdesk::protocol::kProtocolVersion + 1u);
  CHECK(!LooksLikeMediaPacket(MakeSpan(header_only.data(), header_only.size())));
}

TEST(video_wire_send_fragments_carry_header_fields) {
  nycdesk_test::RecordingChannel channel;
  std::vector<std::uint8_t> payload(2500, 0x5A);
  EncodedPacket packet{};
  packet.data = payload.data();
  packet.size = payload.size();
  packet.keyframe = true;
  packet.frame_id = 7;
  packet.pts_us = 66000;

  const Status sent = SendEncodedFrame(channel, packet, 7, 66, 0, 0);
  CHECK_EQ(sent, Status::Ok);
  CHECK_EQ(channel.messages.size(), static_cast<std::size_t>(3));

  const std::size_t expected_sizes[3] = {kMediaHeaderSize + 1200, kMediaHeaderSize + 1200,
                                         kMediaHeaderSize + 100};
  for (std::size_t index = 0; index < channel.messages.size(); ++index) {
    CHECK_EQ(channel.messages[index].size(), expected_sizes[index]);
    MediaHeader header{};
    CHECK(UnpackMediaHeader(channel.messages[index].data(), channel.messages[index].size(), &header));
    CHECK_EQ(static_cast<int>(header.version),
             static_cast<int>(nycdesk::protocol::kProtocolVersion));
    CHECK_EQ(header.kind, static_cast<std::uint8_t>(MediaKind::Video));
    CHECK_EQ(header.frame_id, static_cast<std::uint32_t>(7));
    CHECK_EQ(header.timestamp_ms, static_cast<std::uint32_t>(66));
    CHECK_EQ(header.frag_index, static_cast<std::uint16_t>(index));
    CHECK_EQ(header.frag_total, static_cast<std::uint16_t>(3));
    // 关键帧标记每个分片都带；EndOfFrame 只在末片。
    CHECK_EQ(static_cast<int>(header.flags & FlagBit(MediaFlags::Keyframe)),
             static_cast<int>(FlagBit(MediaFlags::Keyframe)));
    const bool last = index + 1 == channel.messages.size();
    CHECK_EQ(static_cast<int>(header.flags & FlagBit(MediaFlags::EndOfFrame)),
             last ? static_cast<int>(FlagBit(MediaFlags::EndOfFrame)) : 0);
  }
}

// 第二路流（摄像头）：发送侧必须把 stream_id 原样写进每一个分片，接收侧必须逐帧带回来。
// 这条链断了的现象是「客户端把摄像头帧送进桌面解码器」—— 桌面流随之花屏。
TEST(video_wire_stream_id_roundtrips) {
  nycdesk_test::RecordingChannel channel;
  std::vector<std::uint8_t> payload(100, 0x33);
  EncodedPacket packet{};
  packet.data = payload.data();
  packet.size = payload.size();
  packet.keyframe = true;
  CHECK_EQ(SendEncodedFrame(channel, packet, 5, 10, 0, 1), Status::Ok);
  CHECK_EQ(channel.messages.size(), static_cast<std::size_t>(1));

  VideoReceiver receiver;
  for (const std::vector<std::uint8_t>& message : channel.messages) {
    CHECK_EQ(receiver.Push(MakeSpan(message.data(), message.size())), Status::Ok);
  }
  std::vector<std::uint8_t> assembled;
  nycdesk::protocol::MediaHeader header{};
  CHECK(receiver.TakeFrame(&assembled, &header));
  CHECK_EQ(header.stream_id, static_cast<std::uint8_t>(1));
  CHECK_EQ(header.frame_id, static_cast<std::uint32_t>(5));
  CHECK_EQ(assembled.size(), payload.size());
}

TEST(video_wire_send_rejects_empty_packet) {
  nycdesk_test::RecordingChannel channel;
  EncodedPacket packet{};
  CHECK_EQ(SendEncodedFrame(channel, packet, 0, 0, 0, 0), Status::InvalidArgument);
  CHECK(channel.messages.empty());
}

TEST(video_wire_receiver_roundtrip) {
  nycdesk_test::RecordingChannel channel;
  std::vector<std::uint8_t> payload(2500);
  for (std::size_t index = 0; index < payload.size(); ++index) {
    payload[index] = static_cast<std::uint8_t>(index % 251u);
  }
  EncodedPacket packet{};
  packet.data = payload.data();
  packet.size = payload.size();
  packet.keyframe = true;
  CHECK_EQ(SendEncodedFrame(channel, packet, 3, 99, 0, 0), Status::Ok);

  VideoReceiver receiver;
  for (const std::vector<std::uint8_t>& message : channel.messages) {
    CHECK_EQ(receiver.Push(MakeSpan(message.data(), message.size())), Status::Ok);
  }
  std::vector<std::uint8_t> assembled;
  MediaHeader header{};
  CHECK(receiver.TakeFrame(&assembled, &header));
  CHECK_EQ(assembled.size(), payload.size());
  CHECK(std::memcmp(assembled.data(), payload.data(), payload.size()) == 0);
  CHECK_EQ(header.frame_id, static_cast<std::uint32_t>(3));
  CHECK_EQ(header.timestamp_ms, static_cast<std::uint32_t>(99));
  CHECK_EQ(receiver.stats().frames, static_cast<std::uint64_t>(1));
  CHECK_EQ(receiver.stats().keyframes, static_cast<std::uint64_t>(1));
  CHECK_EQ(receiver.stats().dropped, static_cast<std::uint64_t>(0));
  CHECK(!receiver.TakeFrame(&assembled, &header));
}

TEST(video_wire_receiver_assembles_large_keyframe) {
  // 回归：真实桌面 1080p 的 IDR 常超过 FrameAssembler 默认 64 片上限（76.8KB）。
  // 媒体路径必须按最大帧配置组帧上限，否则关键帧整帧判 Overflow 丢弃，
  // 后续 P 帧失去参考 → 解码器一帧也出不来（E5 真实捕获时踩到过）。
  nycdesk_test::RecordingChannel channel;
  std::vector<std::uint8_t> payload(120000, 0x3C);  // 100 片 × 1200B
  EncodedPacket packet{};
  packet.data = payload.data();
  packet.size = payload.size();
  packet.keyframe = true;
  CHECK_EQ(SendEncodedFrame(channel, packet, 11, 5, 0, 0), Status::Ok);
  CHECK_EQ(channel.messages.size(), static_cast<std::size_t>(100));

  VideoReceiver receiver;
  for (const std::vector<std::uint8_t>& message : channel.messages) {
    CHECK_EQ(receiver.Push(MakeSpan(message.data(), message.size())), Status::Ok);
  }
  std::vector<std::uint8_t> assembled;
  MediaHeader header{};
  CHECK(receiver.TakeFrame(&assembled, &header));
  CHECK_EQ(assembled.size(), payload.size());
  CHECK_EQ(header.frame_id, static_cast<std::uint32_t>(11));
  CHECK_EQ(receiver.stats().dropped, static_cast<std::uint64_t>(0));
  CHECK_EQ(receiver.stats().assemble_errors, static_cast<std::uint64_t>(0));
}

TEST(video_wire_receiver_rejects_non_media) {
  VideoReceiver receiver;
  const char json[] = "{}";
  CHECK_EQ(receiver.Push(MakeSpan(reinterpret_cast<const std::uint8_t*>(json), sizeof(json) - 1)),
           Status::InvalidArgument);

  // 首字节像媒体包但没有完整头：Unpack 失败，计入 assemble_errors 而不是崩溃。
  std::vector<std::uint8_t> truncated(kMediaHeaderSize, 0);
  truncated[0] = static_cast<std::uint8_t>(nycdesk::protocol::kProtocolVersion);
  truncated[1] = static_cast<std::uint8_t>(MediaKind::Video);
  truncated[10] = 1;  // frag_total = 1（frag_index 默认 0），但载荷为空 → NoData
  CHECK_EQ(receiver.Push(MakeSpan(truncated.data(), truncated.size())), Status::Ok);
  CHECK_EQ(receiver.stats().assemble_errors, static_cast<std::uint64_t>(1));
}

// 真实关键帧按真实节奏进 **媒体路径**（VideoReceiver，max_fragments 已放大到 2048）：
// 169KB / 141 片、每片间隔 2ms。判据若是「本帧活了多久 > 120ms」，这一帧必然在
// 第 60 片前后被整帧判死（收不齐 → 关键帧永远等不到 → 界面永久黑屏，2026-11-29 现场）。
// 这里用真的 SteadyClock（VideoReceiver 自带），所以节奏是真的时间。
TEST(video_wire_receiver_slow_keyframe_at_real_pace_assembles) {
  nycdesk_test::RecordingChannel channel;
  std::vector<std::uint8_t> payload(169000, 0x5A);  // 141 片 × 1200B（末片 800B）
  EncodedPacket packet{};
  packet.data = payload.data();
  packet.size = payload.size();
  packet.keyframe = true;
  CHECK_EQ(SendEncodedFrame(channel, packet, 12, 7, 0, 0), Status::Ok);
  CHECK_EQ(channel.messages.size(), static_cast<std::size_t>(141));

  VideoReceiver receiver;
  for (const std::vector<std::uint8_t>& message : channel.messages) {
    CHECK_EQ(receiver.Push(MakeSpan(message.data(), message.size())), Status::Ok);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  std::vector<std::uint8_t> assembled;
  MediaHeader header{};
  CHECK(receiver.TakeFrame(&assembled, &header));
  CHECK_EQ(assembled.size(), payload.size());
  CHECK_EQ(header.frame_id, static_cast<std::uint32_t>(12));
  CHECK_EQ(receiver.stats().dropped, static_cast<std::uint64_t>(0));
  CHECK_EQ(receiver.stats().assemble_errors, static_cast<std::uint64_t>(0));
}

// 四类丢弃计数必须**从媒体路径读得到**（诊断行读的是 VideoRecvStats，不是组帧器）。
// 这里用未知流走一遍：改的是 stream_id，其余字节全是真的 MediaHeader。
TEST(video_wire_receiver_exposes_drop_counters) {
  VideoReceiver receiver;

  MediaHeader header{};
  header.version = static_cast<std::uint8_t>(nycdesk::protocol::kProtocolVersion);
  header.kind = static_cast<std::uint8_t>(MediaKind::Video);
  header.frag_total = 1;
  header.stream_id = 9;  // 协议只定义 0/1/2
  std::vector<std::uint8_t> message(kMediaHeaderSize + 8, 0x11);
  const std::array<std::uint8_t, kMediaHeaderSize> packed = PackMediaHeader(header);
  std::memcpy(message.data(), packed.data(), kMediaHeaderSize);

  CHECK_EQ(receiver.Push(MakeSpan(message.data(), message.size())), Status::Ok);
  CHECK_EQ(receiver.stats().dropped_stream, static_cast<std::uint64_t>(1));
  CHECK_EQ(receiver.stats().dropped_overflow, static_cast<std::uint64_t>(0));
  CHECK_EQ(receiver.stats().dropped_timeout, static_cast<std::uint64_t>(0));
  CHECK_EQ(receiver.stats().dropped_mismatch, static_cast<std::uint64_t>(0));
  CHECK_EQ(receiver.stats().dropped, static_cast<std::uint64_t>(1));

  // 已知流照收，计数不动 —— 「没有坏东西」必须配「好东西确实存在」。
  header.stream_id = 1;
  const std::array<std::uint8_t, kMediaHeaderSize> packed_known = PackMediaHeader(header);
  std::memcpy(message.data(), packed_known.data(), kMediaHeaderSize);
  CHECK_EQ(receiver.Push(MakeSpan(message.data(), message.size())), Status::Ok);
  std::vector<std::uint8_t> assembled;
  MediaHeader taken{};
  CHECK(receiver.TakeFrame(&assembled, &taken));
  CHECK_EQ(assembled.size(), static_cast<std::size_t>(8));
  CHECK_EQ(receiver.stats().dropped_stream, static_cast<std::uint64_t>(1));
}

// 接收统计必须按流分开：客户端的 rate feedback 决定被控端**桌面**码率，把摄像头流量
// 算进 recv_bytes 等于告诉被控端"链路凭空变宽了"，桌面该降档时反而不降。
//
// 这条用例同时钉住"全量 = 各路之和"（除未知流）：只改单路忘了全量，会让既有诊断行变哑。
TEST(video_wire_receiver_stats_are_per_stream) {
  VideoReceiver receiver;

  const auto push_complete = [&receiver](std::uint8_t stream_id, std::uint32_t frame_id,
                                         std::size_t bytes) {
    MediaHeader header{};
    header.version = static_cast<std::uint8_t>(nycdesk::protocol::kProtocolVersion);
    header.kind = static_cast<std::uint8_t>(MediaKind::Video);
    header.flags = FlagBit(MediaFlags::Keyframe);
    header.frag_total = 1;
    header.frame_id = frame_id;
    header.stream_id = stream_id;
    std::vector<std::uint8_t> message(kMediaHeaderSize + bytes, 0x22);
    const std::array<std::uint8_t, kMediaHeaderSize> packed = PackMediaHeader(header);
    std::memcpy(message.data(), packed.data(), kMediaHeaderSize);
    return receiver.Push(MakeSpan(message.data(), message.size()));
  };

  CHECK_EQ(push_complete(0, 1, 100), Status::Ok);
  CHECK_EQ(push_complete(1, 2, 40), Status::Ok);

  std::vector<std::uint8_t> assembled;
  MediaHeader taken{};
  CHECK(receiver.TakeFrame(&assembled, &taken));
  CHECK_EQ(taken.stream_id, static_cast<std::uint8_t>(0));
  CHECK_EQ(assembled.size(), static_cast<std::size_t>(100));
  CHECK(receiver.TakeFrame(&assembled, &taken));
  CHECK_EQ(taken.stream_id, static_cast<std::uint8_t>(1));
  CHECK_EQ(assembled.size(), static_cast<std::size_t>(40));

  // 单路：各自的帧数/字节/关键帧，互不串账。
  CHECK_EQ(receiver.stream_stats(0).frames, static_cast<std::uint64_t>(1));
  CHECK_EQ(receiver.stream_stats(0).bytes, static_cast<std::uint64_t>(100));
  CHECK_EQ(receiver.stream_stats(0).keyframes, static_cast<std::uint64_t>(1));
  CHECK_EQ(receiver.stream_stats(1).frames, static_cast<std::uint64_t>(1));
  CHECK_EQ(receiver.stream_stats(1).bytes, static_cast<std::uint64_t>(40));
  CHECK_EQ(receiver.stream_stats(1).keyframes, static_cast<std::uint64_t>(1));

  // 全量：两路之和。
  CHECK_EQ(receiver.stats().frames, static_cast<std::uint64_t>(2));
  CHECK_EQ(receiver.stats().bytes, static_cast<std::uint64_t>(140));

  // 未知流没有归属：只进全量。查单路时退回全量（回调方本来也不该拿它的账本）。
  MediaHeader unknown{};
  unknown.version = static_cast<std::uint8_t>(nycdesk::protocol::kProtocolVersion);
  unknown.kind = static_cast<std::uint8_t>(MediaKind::Video);
  unknown.frag_total = 1;
  unknown.stream_id = 9;
  std::vector<std::uint8_t> message(kMediaHeaderSize + 8, 0x33);
  const std::array<std::uint8_t, kMediaHeaderSize> packed = PackMediaHeader(unknown);
  std::memcpy(message.data(), packed.data(), kMediaHeaderSize);
  CHECK_EQ(receiver.Push(MakeSpan(message.data(), message.size())), Status::Ok);
  CHECK_EQ(receiver.stats().dropped_stream, static_cast<std::uint64_t>(1));
  CHECK_EQ(receiver.stream_stats(0).dropped_stream, static_cast<std::uint64_t>(0));
  CHECK_EQ(receiver.stream_stats(1).dropped_stream, static_cast<std::uint64_t>(0));
  CHECK_EQ(&receiver.stream_stats(9), &receiver.stats());
}
