// TCP framing 单测：粘包 / 半包 / 超长 / 空帧（心跳）/ broken 后不可恢复。
//
// 这四条不是"边界情况"，是 TCP 的日常：
//   * 粘包：一次 recv 拿到三个帧是**正常**的（不是错误路径）；
//   * 半包：帧被切成 1 字节 + 3 字节 + 剩下的部分也是正常的；
//   * 超长：长度字段被污染时必须**立刻**拒收并断开，不能让进程去申请 2 GB；
//   * 空帧：长度 0 用作传输层心跳，解析器不能被它卡住（0 长度最容易写成死循环）。

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/transport/framing.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::transport::AppendFrame;
using nycdesk::transport::kFrameHeaderBytes;
using nycdesk::transport::kMaxMessageBytes;
using nycdesk::transport::FrameReader;

std::vector<std::uint8_t> MakePayload(std::size_t size, std::uint8_t seed) {
  std::vector<std::uint8_t> payload(size);
  for (std::size_t index = 0; index < size; ++index) {
    payload[index] = static_cast<std::uint8_t>(seed + index);
  }
  return payload;
}

ByteSpan SpanOf(const std::vector<std::uint8_t>& bytes) { return MakeSpan(bytes.data(), bytes.size()); }

// 把若干帧拼成一条字节流（模拟"发送方连写三条，接收方一次 recv 全拿到"）。
std::vector<std::uint8_t> Concat(const std::vector<std::vector<std::uint8_t>>& frames) {
  std::vector<std::uint8_t> stream;
  for (const std::vector<std::uint8_t>& frame : frames) {
    AppendFrame(SpanOf(frame), &stream);
  }
  return stream;
}

}  // namespace

TEST(framing_roundtrip_single_frame) {
  const std::vector<std::uint8_t> payload = MakePayload(37, 0x10);
  std::vector<std::uint8_t> stream;
  CHECK_EQ(AppendFrame(SpanOf(payload), &stream), Status::Ok);
  // 帧长 = 4 字节头 + 载荷，头里是小端长度 37。
  CHECK_EQ(stream.size(), kFrameHeaderBytes + payload.size());
  CHECK_EQ(static_cast<unsigned>(stream[0]), 37u);
  CHECK_EQ(static_cast<unsigned>(stream[1]), 0u);

  FrameReader reader;
  std::vector<std::vector<std::uint8_t>> frames;
  CHECK_EQ(reader.Feed(SpanOf(stream), &frames), Status::Ok);
  CHECK_EQ(frames.size(), static_cast<std::size_t>(1));
  CHECK_EQ(frames[0], payload);
  CHECK_EQ(reader.buffered_bytes(), static_cast<std::size_t>(0));
}

TEST(framing_sticky_packets_in_one_feed) {
  // 粘包：三条消息一次到达 → 必须一次吐出三条，且**顺序与内容**都对。
  const std::vector<std::vector<std::uint8_t>> inputs = {MakePayload(5, 1), MakePayload(0, 0), MakePayload(300, 7)};
  const std::vector<std::uint8_t> stream = Concat(inputs);

  FrameReader reader;
  std::vector<std::vector<std::uint8_t>> frames;
  CHECK_EQ(reader.Feed(SpanOf(stream), &frames), Status::Ok);
  CHECK_EQ(frames.size(), static_cast<std::size_t>(3));
  CHECK_EQ(frames[0], inputs[0]);
  CHECK_EQ(frames[1].size(), static_cast<std::size_t>(0));  // 中间那条是空帧（心跳）
  CHECK_EQ(frames[2], inputs[2]);
  CHECK_EQ(reader.buffered_bytes(), static_cast<std::size_t>(0));
}

TEST(framing_half_packets_byte_by_byte) {
  // 半包的最坏形式：一次只来 1 字节。前 4 字节只是长度头，必须一条帧都不吐。
  const std::vector<std::uint8_t> payload = MakePayload(11, 0x40);
  const std::vector<std::uint8_t> stream = Concat({payload});

  FrameReader reader;
  std::vector<std::vector<std::uint8_t>> frames;
  for (std::size_t index = 0; index + 1 < stream.size(); ++index) {
    CHECK_EQ(reader.Feed(MakeSpan(stream.data() + index, 1), &frames), Status::Ok);
    // 还没到最后一字节 → 绝不允许吐出「半条消息」。
    CHECK_EQ(frames.size(), static_cast<std::size_t>(0));
    CHECK_EQ(reader.buffered_bytes(), index + 1);
  }
  CHECK_EQ(reader.Feed(MakeSpan(stream.data() + stream.size() - 1, 1), &frames), Status::Ok);
  CHECK_EQ(frames.size(), static_cast<std::size_t>(1));
  CHECK_EQ(frames[0], payload);
}

TEST(framing_header_split_across_feeds) {
  // 长度头本身被切开（1 字节 + 3 字节）：这是最容易写成「先读 4 字节，读不满就当错误」的坑。
  const std::vector<std::uint8_t> payload = MakePayload(4, 0x20);
  const std::vector<std::uint8_t> stream = Concat({payload});

  FrameReader reader;
  std::vector<std::vector<std::uint8_t>> frames;
  CHECK_EQ(reader.Feed(MakeSpan(stream.data(), 1), &frames), Status::Ok);
  CHECK_EQ(frames.size(), static_cast<std::size_t>(0));
  CHECK_EQ(reader.Feed(MakeSpan(stream.data() + 1, 3), &frames), Status::Ok);
  CHECK_EQ(frames.size(), static_cast<std::size_t>(0));  // 头齐了但载荷还没来
  CHECK_EQ(reader.buffered_bytes(), kFrameHeaderBytes);
  CHECK_EQ(reader.Feed(MakeSpan(stream.data() + 4, stream.size() - 4), &frames), Status::Ok);
  CHECK_EQ(frames.size(), static_cast<std::size_t>(1));
  CHECK_EQ(frames[0], payload);
}

TEST(framing_rejects_oversized_frame_and_stays_broken) {
  // 长度字段声称超过上限：必须**立刻**拒收（连载荷都不等下），且此后永久 broken。
  std::uint8_t header[4] = {0, 0, 0, 0};
  const std::uint32_t too_big = kMaxMessageBytes + 1u;
  header[0] = static_cast<std::uint8_t>(too_big & 0xFFu);
  header[1] = static_cast<std::uint8_t>((too_big >> 8) & 0xFFu);
  header[2] = static_cast<std::uint8_t>((too_big >> 16) & 0xFFu);
  header[3] = static_cast<std::uint8_t>((too_big >> 24) & 0xFFu);

  FrameReader reader;
  std::vector<std::vector<std::uint8_t>> frames;
  CHECK_EQ(reader.Feed(MakeSpan(header, sizeof(header)), &frames), Status::InvalidArgument);
  CHECK_EQ(frames.size(), static_cast<std::size_t>(0));
  CHECK(reader.broken());
  // 错位之后不能"自愈"：再喂一条**完全合法**的帧也必须继续失败，
  // 否则半条垃圾会被当成消息下交（静默错里最难查的一种）。
  const std::vector<std::uint8_t> good = Concat({MakePayload(3, 0)});
  CHECK_EQ(reader.Feed(SpanOf(good), &frames), Status::InvalidArgument);
  CHECK_EQ(frames.size(), static_cast<std::size_t>(0));
  // 只有显式 Reset（重连）才能恢复。
  reader.Reset();
  CHECK(!reader.broken());
  CHECK_EQ(reader.Feed(SpanOf(good), &frames), Status::Ok);
  CHECK_EQ(frames.size(), static_cast<std::size_t>(1));
}

TEST(framing_append_rejects_oversized_without_touching_output) {
  // 发送侧同一上限：超限时**一个字节都不写**（避免半帧污染发送缓冲，那是"下一条消息错位"的起点）。
  std::vector<std::uint8_t> out;
  const std::vector<std::uint8_t> first = MakePayload(9, 1);
  CHECK_EQ(AppendFrame(SpanOf(first), &out), Status::Ok);
  const std::size_t before = out.size();

  std::vector<std::uint8_t> huge(static_cast<std::size_t>(kMaxMessageBytes) + 1u, 0xAB);
  CHECK_EQ(AppendFrame(SpanOf(huge), &out), Status::InvalidArgument);
  CHECK_EQ(out.size(), before);
}

TEST(framing_max_payload_is_accepted_exactly) {
  // 上限本身必须**可接受**（差一错误会让 1 MiB 这条合法消息发不出去）。
  std::vector<std::uint8_t> payload(static_cast<std::size_t>(kMaxMessageBytes), 0x5A);
  std::vector<std::uint8_t> stream;
  CHECK_EQ(AppendFrame(SpanOf(payload), &stream), Status::Ok);
  CHECK_EQ(stream.size(), static_cast<std::size_t>(kMaxMessageBytes) + kFrameHeaderBytes);

  FrameReader reader;
  std::vector<std::vector<std::uint8_t>> frames;
  CHECK_EQ(reader.Feed(SpanOf(stream), &frames), Status::Ok);
  CHECK_EQ(frames.size(), static_cast<std::size_t>(1));
  CHECK_EQ(frames[0].size(), static_cast<std::size_t>(kMaxMessageBytes));
}

TEST(framing_max_bytes_comes_from_generated_header) {
  // 上限是**协议常量**，不是本层字面量：Go 侧 wire 与 C++ 侧必须同值，
  // 否则「一端拒收、一端接受」只在发大消息时偶发断链。
  CHECK_EQ(static_cast<std::uint32_t>(kMaxMessageBytes), static_cast<std::uint32_t>(nycdesk::protocol::kMaxMessageBytes));
  CHECK_EQ(static_cast<std::uint32_t>(kMaxMessageBytes), static_cast<std::uint32_t>(1048576));
}

TEST(framing_empty_frames_do_not_stall_parser) {
  // 空帧（长度 0）是心跳。最容易写错的地方：解析时 `length == 0` 被当成"还没收全"而卡住。
  std::vector<std::uint8_t> stream;
  CHECK_EQ(AppendFrame(ByteSpan{}, &stream), Status::Ok);
  CHECK_EQ(AppendFrame(ByteSpan{}, &stream), Status::Ok);
  CHECK_EQ(stream.size(), kFrameHeaderBytes * 2);

  FrameReader reader;
  std::vector<std::vector<std::uint8_t>> frames;
  CHECK_EQ(reader.Feed(SpanOf(stream), &frames), Status::Ok);
  CHECK_EQ(frames.size(), static_cast<std::size_t>(2));
  CHECK_EQ(frames[0].size(), static_cast<std::size_t>(0));
  CHECK_EQ(frames[1].size(), static_cast<std::size_t>(0));
  CHECK_EQ(reader.buffered_bytes(), static_cast<std::size_t>(0));

  // 空帧之后紧跟真实消息也必须正常（心跳不能"吃掉"下一帧的头）。
  std::vector<std::uint8_t> mixed;
  CHECK_EQ(AppendFrame(ByteSpan{}, &mixed), Status::Ok);
  const std::vector<std::uint8_t> payload = MakePayload(6, 0x77);
  CHECK_EQ(AppendFrame(SpanOf(payload), &mixed), Status::Ok);
  FrameReader second;
  std::vector<std::vector<std::uint8_t>> out;
  CHECK_EQ(second.Feed(SpanOf(mixed), &out), Status::Ok);
  CHECK_EQ(out.size(), static_cast<std::size_t>(2));
  CHECK_EQ(out[1], payload);
}

TEST(framing_many_splits_reassemble_in_order) {
  // 三条消息按不规则切分（1/2/5/3…）喂进去：必须逐条还原且顺序不变。
  const std::vector<std::vector<std::uint8_t>> inputs = {MakePayload(64, 9), MakePayload(1, 0), MakePayload(257, 3)};
  const std::vector<std::uint8_t> stream = Concat(inputs);

  const std::size_t pattern[] = {1, 2, 5, 3, 7, 11};
  FrameReader reader;
  std::vector<std::vector<std::uint8_t>> frames;
  std::size_t offset = 0;
  std::size_t step = 0;
  while (offset < stream.size()) {
    const std::size_t take = std::min(pattern[step % 6], stream.size() - offset);
    CHECK_EQ(reader.Feed(MakeSpan(stream.data() + offset, take), &frames), Status::Ok);
    offset += take;
    ++step;
  }
  CHECK_EQ(frames.size(), static_cast<std::size_t>(3));
  for (std::size_t index = 0; index < frames.size(); ++index) {
    CHECK_EQ(frames[index], inputs[index]);
  }
}
