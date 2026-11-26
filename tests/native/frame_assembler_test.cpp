// B3 帧分片重组单测：乱序 / 重复 / total 不一致 / 跨帧跳跃 / 超时 / 溢出 / 迟到旧帧。
//
// 这些用例直接对应 G0「黑屏可恢复」里的恢复路径：什么时候该 NACK、什么时候该要关键帧。
// 判错了要么白刷关键帧（卡顿），要么永远不恢复（黑屏）。

#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/frame_assembler.hpp"

namespace {

using nycdesk::AssemblerConfig;
using nycdesk::AssembledFrame;
using nycdesk::AssemblyResult;
using nycdesk::AssemblyStatus;
using nycdesk::DropReason;
using nycdesk::FakeClock;
using nycdesk::FrameAssembler;
using nycdesk::MakeSpan;
using nycdesk::protocol::MediaHeader;

constexpr std::uint16_t kKeyframeBit =
    static_cast<std::uint16_t>(1u << static_cast<std::uint16_t>(nycdesk::protocol::MediaFlags::Keyframe));

MediaHeader MakeHeader(std::uint32_t frame_id, std::uint16_t index, std::uint16_t total, bool keyframe) {
  MediaHeader header;
  header.version = 1;
  header.kind = static_cast<std::uint8_t>(nycdesk::protocol::MediaKind::Video);
  header.flags = keyframe ? kKeyframeBit : static_cast<std::uint16_t>(0);
  header.frame_id = frame_id;
  header.frag_index = index;
  header.frag_total = total;
  header.timestamp_ms = 1000u;
  return header;
}

std::vector<std::uint8_t> Payload(std::uint8_t value, std::size_t size) {
  return std::vector<std::uint8_t>(size, value);
}

AssemblyResult Feed(FrameAssembler& assembler, std::uint32_t frame_id, std::uint16_t index, std::uint16_t total,
                    std::uint8_t value, std::size_t size, bool keyframe = true) {
  const std::vector<std::uint8_t> payload = Payload(value, size);
  return assembler.OnPacket(MakeHeader(frame_id, index, total, keyframe), MakeSpan(payload.data(), payload.size()));
}

AssemblerConfig DefaultConfig() { return AssemblerConfig{}; }

}  // namespace

TEST(frame_assembler_in_order_completes) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);

  CHECK_EQ(Feed(assembler, 100, 0, 2, 0xAA, 3).status, AssemblyStatus::Incomplete);
  const AssemblyResult result = Feed(assembler, 100, 1, 2, 0xBB, 3);
  CHECK_EQ(result.status, AssemblyStatus::Complete);
  CHECK_EQ(result.frame_id, static_cast<std::uint32_t>(100));
  CHECK_EQ(result.reason, DropReason::None);
  CHECK(result.keyframe);

  const std::optional<AssembledFrame> frame = assembler.TakeFrame();
  CHECK(frame.has_value());
  CHECK_EQ(frame->payload.size(), static_cast<std::size_t>(6));
  CHECK_EQ(frame->payload[0], static_cast<std::uint8_t>(0xAA));
  CHECK_EQ(frame->payload[5], static_cast<std::uint8_t>(0xBB));
  CHECK(!assembler.TakeFrame().has_value());  // 取走即空，不能重复交付
}

TEST(frame_assembler_out_of_order_keeps_index_order) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);
  // 先到 frag 1，再到 frag 0：拼出来的顺序必须是 0 在前。
  CHECK_EQ(Feed(assembler, 7, 1, 2, 0x22, 2).status, AssemblyStatus::Incomplete);
  CHECK_EQ(Feed(assembler, 7, 0, 2, 0x11, 2).status, AssemblyStatus::Complete);

  const std::optional<AssembledFrame> frame = assembler.TakeFrame();
  CHECK(frame.has_value());
  CHECK_EQ(frame->payload[0], static_cast<std::uint8_t>(0x11));
  CHECK_EQ(frame->payload[3], static_cast<std::uint8_t>(0x22));
}

TEST(frame_assembler_duplicate_fragment_is_idempotent) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);
  CHECK_EQ(Feed(assembler, 9, 0, 2, 0x33, 3).status, AssemblyStatus::Incomplete);
  CHECK_EQ(Feed(assembler, 9, 0, 2, 0x33, 3).status, AssemblyStatus::Incomplete);  // 重复
  CHECK_EQ(Feed(assembler, 9, 1, 2, 0x44, 3).status, AssemblyStatus::Complete);

  const std::optional<AssembledFrame> frame = assembler.TakeFrame();
  CHECK(frame.has_value());
  CHECK_EQ(frame->payload.size(), static_cast<std::size_t>(6));  // 不是 9：重复分片没被拼两次
  CHECK_EQ(frame->payload[0], static_cast<std::uint8_t>(0x33));
  CHECK_EQ(frame->payload[3], static_cast<std::uint8_t>(0x44));
}

TEST(frame_assembler_total_mismatch_drops_and_requests_keyframe) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);
  CHECK_EQ(Feed(assembler, 20, 0, 2, 0x55, 2).status, AssemblyStatus::Incomplete);

  const AssemblyResult result = Feed(assembler, 20, 1, 3, 0x66, 2);  // 同帧 total 变了
  CHECK_EQ(result.status, AssemblyStatus::Dropped);
  CHECK_EQ(result.reason, DropReason::TotalMismatch);
  CHECK(!assembler.has_open_frame());

  const std::optional<std::uint32_t> keyframe = assembler.PollKeyframeRequest();
  CHECK(keyframe.has_value());
  CHECK_EQ(*keyframe, static_cast<std::uint32_t>(20));
  CHECK(!assembler.PollKeyframeRequest().has_value());  // 只报一次
}

TEST(frame_assembler_large_gap_requests_keyframe) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);  // frame_gap_drop = 2
  CHECK_EQ(Feed(assembler, 10, 0, 2, 0x01, 2).status, AssemblyStatus::Incomplete);
  CHECK_EQ(Feed(assembler, 13, 0, 2, 0x02, 2).status, AssemblyStatus::Incomplete);  // 跳跃 3 > 2

  const std::optional<std::uint32_t> keyframe = assembler.PollKeyframeRequest();
  CHECK(keyframe.has_value());
  CHECK_EQ(*keyframe, static_cast<std::uint32_t>(13));
  CHECK(assembler.has_open_frame());
}

// 整帧丢失（3 帧全丢，中间一帧都没收到）：必须照样请求关键帧。
//
// 这条用例守的是「跨帧跳跃」策略的一个盲区：旧实现只在**有未收齐的帧**时才比较
// 跳跃，于是「每帧都收齐、中间几帧整帧丢失」这条最常见的丢包形态永远不触发请求，
// 现象正是丢包后花屏不恢复、而组帧器统计里 dropped 也不涨。
TEST(frame_assembler_gap_after_completed_frame_requests_keyframe) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);  // frame_gap_drop = 2
  CHECK_EQ(Feed(assembler, 10, 0, 1, 0x01, 2).status, AssemblyStatus::Complete);
  // 11/12 整帧丢失（一个分片都没到），13 到达。
  CHECK_EQ(Feed(assembler, 13, 0, 1, 0x02, 2).status, AssemblyStatus::Complete);

  const std::optional<std::uint32_t> keyframe = assembler.PollKeyframeRequest();
  CHECK(keyframe.has_value());
  if (keyframe.has_value()) {
    CHECK_EQ(*keyframe, static_cast<std::uint32_t>(13));
  }
  CHECK(!assembler.PollKeyframeRequest().has_value());  // 只报一次
}

TEST(frame_assembler_small_gap_does_not_force_keyframe) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);
  CHECK_EQ(Feed(assembler, 10, 0, 2, 0x01, 2).status, AssemblyStatus::Incomplete);
  CHECK_EQ(Feed(assembler, 11, 0, 2, 0x02, 2).status, AssemblyStatus::Incomplete);  // 跳跃 1，可容忍

  CHECK(!assembler.PollKeyframeRequest().has_value());
}

TEST(frame_assembler_timeout_clears_frame_and_requests_keyframe) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);  // timeout = 120000us
  CHECK_EQ(Feed(assembler, 30, 0, 3, 0x77, 2).status, AssemblyStatus::Incomplete);
  CHECK(assembler.has_open_frame());

  clock.AdvanceUs(120001);
  const std::optional<std::vector<std::uint16_t>> nack = assembler.PollNack(clock.NowUs());
  CHECK(!nack.has_value());          // 超时后没有「待补的帧」了
  CHECK(!assembler.has_open_frame()); // 僵尸帧被清掉，不会一直吃内存
  CHECK(assembler.PollKeyframeRequest().has_value());
}

TEST(frame_assembler_nack_lists_missing_fragments_and_is_rate_limited) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);
  CHECK_EQ(Feed(assembler, 40, 0, 3, 0x88, 2).status, AssemblyStatus::Incomplete);

  // 刚开帧时不要立刻 NACK（给对端一点重排时间）：间隔 = timeout/4 = 30ms
  CHECK(!assembler.PollNack(clock.NowUs()).has_value());

  clock.AdvanceUs(30000);
  const std::optional<std::vector<std::uint16_t>> first = assembler.PollNack(clock.NowUs());
  CHECK(first.has_value());
  CHECK_EQ(first->size(), static_cast<std::size_t>(2));
  CHECK_EQ((*first)[0], static_cast<std::uint16_t>(1));
  CHECK_EQ((*first)[1], static_cast<std::uint16_t>(2));

  // 同一时刻再问一次：限速，不重复报
  CHECK(!assembler.PollNack(clock.NowUs()).has_value());

  clock.AdvanceUs(30000);
  CHECK(assembler.PollNack(clock.NowUs()).has_value());
}

TEST(frame_assembler_rejects_oversized_frame) {
  FakeClock clock;
  AssemblerConfig config;
  config.max_fragments = 4;
  FrameAssembler assembler(config, clock);
  const AssemblyResult result = Feed(assembler, 50, 0, 5, 0x99, 2);
  CHECK_EQ(result.status, AssemblyStatus::Dropped);
  CHECK_EQ(result.reason, DropReason::Overflow);
  CHECK(assembler.PollKeyframeRequest().has_value());
}

TEST(frame_assembler_rejects_invalid_fragment_metadata) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);

  CHECK_EQ(Feed(assembler, 60, 0, 0, 0x11, 2).reason, DropReason::NoData);
  CHECK_EQ(Feed(assembler, 60, 2, 2, 0x11, 2).reason, DropReason::NoData);  // frag_index 越界

  const std::uint8_t value = 0x11;
  const MediaHeader header = MakeHeader(60, 0, 1, true);
  const nycdesk::ByteSpan empty = nycdesk::MakeSpan(&value, 0);
  CHECK_EQ(assembler.OnPacket(header, empty).reason, DropReason::NoData);  // 空载荷
}

TEST(frame_assembler_late_old_frame_is_rejected) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);
  CHECK_EQ(Feed(assembler, 70, 0, 1, 0xAA, 2).status, AssemblyStatus::Complete);
  CHECK(assembler.TakeFrame().has_value());
  assembler.PollKeyframeRequest();

  const AssemblyResult late = Feed(assembler, 69, 0, 1, 0xBB, 2);
  CHECK_EQ(late.status, AssemblyStatus::Dropped);
  CHECK_EQ(late.reason, DropReason::TooOld);
}

TEST(frame_assembler_decodes_keyframe_flag) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);
  CHECK_EQ(Feed(assembler, 80, 0, 1, 0x01, 2, false).status, AssemblyStatus::Complete);
  std::optional<AssembledFrame> frame = assembler.TakeFrame();
  CHECK(frame.has_value());
  CHECK(!frame->keyframe);

  CHECK_EQ(Feed(assembler, 81, 0, 1, 0x02, 2, true).status, AssemblyStatus::Complete);
  frame = assembler.TakeFrame();
  CHECK(frame.has_value());
  CHECK(frame->keyframe);
}

TEST(frame_assembler_reset_clears_state_and_requests_keyframe) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);
  CHECK_EQ(Feed(assembler, 90, 0, 2, 0x01, 2).status, AssemblyStatus::Incomplete);
  CHECK(assembler.has_open_frame());

  assembler.Reset(DropReason::Timeout);
  CHECK(!assembler.has_open_frame());
  CHECK_EQ(assembler.last_reset_reason(), DropReason::Timeout);
  CHECK(assembler.PollKeyframeRequest().has_value());

  assembler.Reset(DropReason::None);
  CHECK(!assembler.PollKeyframeRequest().has_value());  // None 不触发关键帧
}

TEST(frame_assembler_single_fragment_frame_completes_immediately) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);
  const AssemblyResult result = Feed(assembler, 95, 0, 1, 0xCC, 128);
  CHECK_EQ(result.status, AssemblyStatus::Complete);
  const std::optional<AssembledFrame> frame = assembler.TakeFrame();
  CHECK(frame.has_value());
  CHECK_EQ(frame->payload.size(), static_cast<std::size_t>(128));
}

TEST(frame_assembler_drop_reason_names_are_stable) {
  CHECK_EQ(std::string(nycdesk::DropReasonName(DropReason::None)), std::string("None"));
  CHECK_EQ(std::string(nycdesk::DropReasonName(DropReason::TooOld)), std::string("TooOld"));
  CHECK_EQ(std::string(nycdesk::DropReasonName(DropReason::Overflow)), std::string("Overflow"));
  CHECK_EQ(std::string(nycdesk::DropReasonName(DropReason::Timeout)), std::string("Timeout"));
  CHECK_EQ(std::string(nycdesk::DropReasonName(DropReason::TotalMismatch)), std::string("TotalMismatch"));
  CHECK_EQ(std::string(nycdesk::DropReasonName(DropReason::NoData)), std::string("NoData"));
}
