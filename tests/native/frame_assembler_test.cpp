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
using nycdesk::KeyframeRequest;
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
  CHECK_EQ(assembler.drop_counters().mismatch, static_cast<std::uint64_t>(1));
  CHECK(!assembler.has_open_frame());

  const std::optional<KeyframeRequest> keyframe = assembler.PollKeyframeRequest();
  CHECK(keyframe.has_value());
  CHECK_EQ(keyframe->frame_id, static_cast<std::uint32_t>(20));
  CHECK(!assembler.PollKeyframeRequest().has_value());  // 只报一次
}

TEST(frame_assembler_large_gap_requests_keyframe) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);  // frame_gap_drop = 2
  CHECK_EQ(Feed(assembler, 10, 0, 2, 0x01, 2).status, AssemblyStatus::Incomplete);
  CHECK_EQ(Feed(assembler, 13, 0, 2, 0x02, 2).status, AssemblyStatus::Incomplete);  // 跳跃 3 > 2

  const std::optional<KeyframeRequest> keyframe = assembler.PollKeyframeRequest();
  CHECK(keyframe.has_value());
  CHECK_EQ(keyframe->frame_id, static_cast<std::uint32_t>(13));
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

  const std::optional<KeyframeRequest> keyframe = assembler.PollKeyframeRequest();
  CHECK(keyframe.has_value());
  if (keyframe.has_value()) {
    CHECK_EQ(keyframe->frame_id, static_cast<std::uint32_t>(13));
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
  CHECK_EQ(assembler.drop_counters().overflow, static_cast<std::uint64_t>(1));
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
  CHECK_EQ(std::string(nycdesk::DropReasonName(DropReason::UnknownStream)), std::string("UnknownStream"));
}

// ---------------------------------------------------------------------------
// 真实关键帧的形状（NYCD-61 2026-11-29 抓包实测）：
//   每 30 帧一个关键帧、约 169KB、切成 **141 片**；P 帧单片约 416B。
// 下面三条用例都按这个形状喂数据，而不是用 2 片的小帧自欺欺人 —— 141 片正是
// 默认 max_fragments=64 会整帧拒收、120ms 帧龄超时会整帧判死的那个尺寸。
// ---------------------------------------------------------------------------
constexpr std::uint16_t kRealKeyframeFragments = 141;
constexpr std::size_t kRealKeyframeFragmentBytes = 1200;  // = protocol::kMaxFragmentPayload
constexpr std::uint64_t kRealFragmentGapUs = 8000;        // 141 片 × 8ms ≈ 1.13s（4G + 隧道）

TEST(frame_assembler_real_keyframe_of_141_fragments_assembles) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);  // 默认配置就是真实路径之外的那条路

  AssemblyResult last;
  for (std::uint16_t index = 0; index < kRealKeyframeFragments; ++index) {
    last = Feed(assembler, 300, index, kRealKeyframeFragments, static_cast<std::uint8_t>(index & 0xFFu),
                kRealKeyframeFragmentBytes);
    if (index + 1 < kRealKeyframeFragments) {
      CHECK_EQ(last.status, AssemblyStatus::Incomplete);
      clock.AdvanceUs(kRealFragmentGapUs);
    }
  }

  CHECK_EQ(last.status, AssemblyStatus::Complete);
  CHECK(last.keyframe);
  const std::optional<AssembledFrame> frame = assembler.TakeFrame();
  CHECK(frame.has_value());
  if (frame.has_value()) {
    CHECK_EQ(frame->payload.size(), static_cast<std::size_t>(kRealKeyframeFragments) * kRealKeyframeFragmentBytes);
    CHECK_EQ(frame->payload[0], static_cast<std::uint8_t>(0));
    CHECK_EQ(frame->payload[kRealKeyframeFragmentBytes * 140u], static_cast<std::uint8_t>(140 & 0xFF));
  }
}

TEST(frame_assembler_real_keyframe_out_of_order_assembles) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);

  // 倒序到达：拼出来的顺序仍必须是 frag_index 升序，不是到达顺序。
  AssemblyResult last;
  for (std::uint16_t step = 0; step < kRealKeyframeFragments; ++step) {
    const std::uint16_t index = static_cast<std::uint16_t>(kRealKeyframeFragments - 1u - step);
    last = Feed(assembler, 301, index, kRealKeyframeFragments, static_cast<std::uint8_t>(index & 0xFFu),
                kRealKeyframeFragmentBytes);
    if (step + 1 < kRealKeyframeFragments) {
      CHECK_EQ(last.status, AssemblyStatus::Incomplete);
      clock.AdvanceUs(kRealFragmentGapUs);
    }
  }

  CHECK_EQ(last.status, AssemblyStatus::Complete);
  const std::optional<AssembledFrame> frame = assembler.TakeFrame();
  CHECK(frame.has_value());
  if (frame.has_value()) {
    CHECK_EQ(frame->payload.size(), static_cast<std::size_t>(kRealKeyframeFragments) * kRealKeyframeFragmentBytes);
    CHECK_EQ(frame->payload[0], static_cast<std::uint8_t>(0));
    CHECK_EQ(frame->payload[kRealKeyframeFragmentBytes * 140u], static_cast<std::uint8_t>(140 & 0xFF));
  }
}

// 放松超时判据**不许**把超时取消：链路真的不吭声了，这一帧必须被清掉并要关键帧。
// 同帧分片之间 8ms 一路收得住，收了一半静默 121ms —— 判的是「静默」，不是「帧龄」。
TEST(frame_assembler_idle_silence_still_drops_frame) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);
  for (std::uint16_t index = 0; index < 10; ++index) {
    CHECK_EQ(Feed(assembler, 302, index, kRealKeyframeFragments, 0x5A, kRealKeyframeFragmentBytes).status,
             AssemblyStatus::Incomplete);
    clock.AdvanceUs(kRealFragmentGapUs);
  }
  CHECK(assembler.has_open_frame());

  clock.AdvanceUs(121000);
  CHECK(!assembler.PollNack(clock.NowUs()).has_value());
  CHECK(!assembler.has_open_frame());
  const std::optional<KeyframeRequest> keyframe = assembler.PollKeyframeRequest();
  CHECK(keyframe.has_value());
  if (keyframe.has_value()) {
    CHECK_EQ(keyframe->frame_id, static_cast<std::uint32_t>(302));
  }
  CHECK_EQ(assembler.drop_counters().timeout, static_cast<std::uint64_t>(1));
}

// 默认上限要能被钉住：分片上限由帧长上限**推导**（2MiB / 1200B = 1748 片），不是魔数。
// 这条用例是防回退的：谁把 1748 改回 64（或换成另一个说不出来源的数），它就红。
TEST(frame_assembler_default_fragment_limit_derives_from_frame_bytes) {
  const AssemblerConfig config;
  CHECK_EQ(config.max_frame_bytes, static_cast<std::uint32_t>(2u * 1024u * 1024u));
  CHECK_EQ(config.max_fragments, static_cast<std::uint16_t>(1748));
  CHECK(config.max_fragments > static_cast<std::uint16_t>(kRealKeyframeFragments * 10u));
  // 推导关系本身：上限片数 × 单片上限 ≈ 帧长上限（向上取整最多多一片）。
  CHECK(static_cast<std::uint32_t>(config.max_fragments) * 1200u <= config.max_frame_bytes + 1200u);
}

// 绝对寿命上限：每 100ms 一片（「刚好不超时」），但一帧从首片算起超过 5s → 必须丢。
// 没有这条，一个挤牙膏的对端能永远占着组帧状态、一片都不丢（内存常驻）。
TEST(frame_assembler_frame_age_ceiling_drops_dribbled_frame) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);  // idle 120ms / age 5s

  for (int index = 0; index < 51; ++index) {
    CHECK_EQ(Feed(assembler, 303, static_cast<std::uint16_t>(index), kRealKeyframeFragments, 0x11, 1000).status,
             AssemblyStatus::Incomplete);
    clock.AdvanceUs(100000);  // 100ms < 120ms 静默阈值：只看静默的话永远不会超时
  }
  CHECK_EQ(assembler.drop_counters().timeout, static_cast<std::uint64_t>(1));

  // 之后彻底静默 121ms：新开的那帧也该按静默超时被丢 —— 两条判据都在。
  clock.AdvanceUs(121000);
  CHECK(!assembler.PollNack(clock.NowUs()).has_value());
  CHECK(!assembler.has_open_frame());
  CHECK_EQ(assembler.drop_counters().timeout, static_cast<std::uint64_t>(2));
}

// 在飞预算：上层没取走的 ready_ 占着字节，新帧进来时把它挤掉 —— 丢**最旧**的、保留新的、
// 并且计数。实时视频里旧帧留着没有意义，画面要跟上最新那帧。
TEST(frame_assembler_in_flight_budget_drops_oldest_frame) {
  FakeClock clock;
  AssemblerConfig config;
  config.max_frame_bytes = 3000;       // → max_fragments = 3 片
  config.max_in_flight_bytes = 3000;   // 一帧 2400B 放得下，两帧放不下
  FrameAssembler assembler(config, clock);

  CHECK_EQ(Feed(assembler, 400, 0, 2, 0xAA, 1200).status, AssemblyStatus::Incomplete);
  CHECK_EQ(Feed(assembler, 400, 1, 2, 0xBB, 1200).status, AssemblyStatus::Complete);  // ready_ = 2400B
  CHECK_EQ(Feed(assembler, 401, 0, 2, 0xCC, 1200).status, AssemblyStatus::Incomplete);  // 2400 + 1200 > 3000

  CHECK_EQ(assembler.drop_counters().overflow, static_cast<std::uint64_t>(1));
  CHECK(!assembler.TakeFrame().has_value());  // 旧帧真的被丢掉了，不是只记了个数
  CHECK(assembler.has_open_frame());          // 新帧还在拼

  CHECK_EQ(Feed(assembler, 401, 1, 2, 0xDD, 1200).status, AssemblyStatus::Complete);
  const std::optional<AssembledFrame> frame = assembler.TakeFrame();
  CHECK(frame.has_value());
  if (frame.has_value()) {
    CHECK_EQ(frame->frame_id, static_cast<std::uint32_t>(401));
    CHECK_EQ(frame->payload.size(), static_cast<std::size_t>(2400));
    CHECK_EQ(frame->payload[0], static_cast<std::uint8_t>(0xCC));
    CHECK_EQ(frame->payload[2399], static_cast<std::uint8_t>(0xDD));
  }
}

// 未知流：协议只定义 0/1（host→client）与 2（client→host）。别的流号直接丢并计数，
// 既不建组帧状态，也不请求关键帧（那不是链路坏了）。
TEST(frame_assembler_unknown_stream_is_dropped_and_counted) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);

  MediaHeader header = MakeHeader(500, 0, 1, true);
  header.stream_id = 7;
  const std::vector<std::uint8_t> payload = Payload(0x77, 16);
  const AssemblyResult result = assembler.OnPacket(header, MakeSpan(payload.data(), payload.size()));

  CHECK_EQ(result.status, AssemblyStatus::Dropped);
  CHECK_EQ(result.reason, DropReason::UnknownStream);
  CHECK(!assembler.has_open_frame());
  CHECK(!assembler.PollKeyframeRequest().has_value());
  CHECK_EQ(assembler.drop_counters().stream, static_cast<std::uint64_t>(1));
  CHECK_EQ(assembler.drop_counters().overflow, static_cast<std::uint64_t>(0));

  // 已知流照收：0/1/2 三路都不该被这条闸误伤。
  for (std::uint8_t stream = 0; stream <= 2; ++stream) {
    MediaHeader known = MakeHeader(static_cast<std::uint32_t>(510 + stream), 0, 1, false);
    known.stream_id = stream;
    CHECK_EQ(assembler.OnPacket(known, MakeSpan(payload.data(), payload.size())).status,
             AssemblyStatus::Complete);
    CHECK(assembler.TakeFrame().has_value());
  }
  CHECK_EQ(assembler.drop_counters().stream, static_cast<std::uint64_t>(1));
}

// 两路流交错：桌面（0）与摄像头（1）共用一条通道，分片会交替到达。
//
// 这条用例守的是「多路流必须各有独立重组状态」：单槽实现会把后到的那一路的分片
// 判成「同帧 frag_total 突变」（TotalMismatch）或「迟到的旧帧」（TooOld），
// 现象是两路同时花屏，而 dropped 计数只在 mismatch/timeout 上涨 —— 事后极难归因。
TEST(frame_assembler_interleaved_streams_do_not_mix) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);

  // 两路都用 frame_id=900（同一时刻的两路帧号相同是最自然的形态）。
  MediaHeader desktop = MakeHeader(900, 0, 2, false);
  desktop.stream_id = 0;
  MediaHeader camera = MakeHeader(900, 0, 2, true);
  camera.stream_id = 1;
  const std::vector<std::uint8_t> desktop_first = Payload(0x11, 40);
  const std::vector<std::uint8_t> camera_first = Payload(0x22, 40);
  CHECK_EQ(assembler.OnPacket(desktop, MakeSpan(desktop_first.data(), desktop_first.size())).status,
           AssemblyStatus::Incomplete);
  CHECK_EQ(assembler.OnPacket(camera, MakeSpan(camera_first.data(), camera_first.size())).status,
           AssemblyStatus::Incomplete);
  CHECK_EQ(assembler.drop_counters().mismatch, static_cast<std::uint64_t>(0));

  MediaHeader desktop2 = MakeHeader(900, 1, 2, false);
  desktop2.stream_id = 0;
  const std::vector<std::uint8_t> desktop_second = Payload(0x33, 40);
  CHECK_EQ(assembler.OnPacket(desktop2, MakeSpan(desktop_second.data(), desktop_second.size())).status,
           AssemblyStatus::Complete);

  MediaHeader camera2 = MakeHeader(900, 1, 2, true);
  camera2.stream_id = 1;
  const std::vector<std::uint8_t> camera_second = Payload(0x44, 40);
  CHECK_EQ(assembler.OnPacket(camera2, MakeSpan(camera_second.data(), camera_second.size())).status,
           AssemblyStatus::Complete);

  // 两帧都必须完整交付，且各自带上自己的 stream_id（客户端据此选解码器）。
  const std::optional<AssembledFrame> first = assembler.TakeFrame();
  const std::optional<AssembledFrame> second = assembler.TakeFrame();
  CHECK(first.has_value());
  CHECK(second.has_value());
  if (first.has_value() && second.has_value()) {
    CHECK_EQ(first->header.stream_id, static_cast<std::uint8_t>(0));
    CHECK_EQ(second->header.stream_id, static_cast<std::uint8_t>(1));
    CHECK_EQ(first->payload.size(), static_cast<std::size_t>(80));
    CHECK_EQ(second->payload.size(), static_cast<std::size_t>(80));
    CHECK_EQ(first->payload[0], static_cast<std::uint8_t>(0x11));
    CHECK_EQ(second->payload[0], static_cast<std::uint8_t>(0x22));
    CHECK_EQ(first->payload[79], static_cast<std::uint8_t>(0x33));
    CHECK_EQ(second->payload[79], static_cast<std::uint8_t>(0x44));
    CHECK(second->keyframe);
  }
  CHECK(!assembler.TakeFrame().has_value());
}

// 跨帧跳跃的关键帧请求必须带上**那一**路的 stream_id：对桌面流请求 IDR 救不了摄像头流。
TEST(frame_assembler_stream_gap_requests_stream_scoped_keyframe) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);  // frame_gap_drop = 2
  const std::vector<std::uint8_t> payload = Payload(0x55, 32);

  MediaHeader camera = MakeHeader(10, 0, 1, true);
  camera.stream_id = 1;
  CHECK_EQ(assembler.OnPacket(camera, MakeSpan(payload.data(), payload.size())).status,
           AssemblyStatus::Complete);
  CHECK(assembler.TakeFrame().has_value());

  // 摄像头流整帧丢失 11/12，13 到达 → 请求关键帧，且必须是 stream 1。
  MediaHeader camera_gap = MakeHeader(13, 0, 1, false);
  camera_gap.stream_id = 1;
  CHECK_EQ(assembler.OnPacket(camera_gap, MakeSpan(payload.data(), payload.size())).status,
           AssemblyStatus::Complete);
  const std::optional<KeyframeRequest> request = assembler.PollKeyframeRequest();
  CHECK(request.has_value());
  if (request.has_value()) {
    CHECK_EQ(request->stream_id, static_cast<std::uint8_t>(1));
    CHECK_EQ(request->frame_id, static_cast<std::uint32_t>(13));
  }
}

// 丢弃计数必须按流归账：摄像头流的一次超时/错片，不能被读成「桌面在丢帧」。
//
// 为什么这条单测重要：被控端的码率自适应和客户端的 rate feedback 都拿桌面流的
// 丢帧当信号。混在一起时，用户一开摄像头（自己的相机偶尔超时）桌面就跟着降档，
// 而日志上看起来"是链路丢了桌面帧"——归因会彻底走偏。
TEST(frame_assembler_drop_counters_are_attributed_per_stream) {
  FakeClock clock;
  FrameAssembler assembler(DefaultConfig(), clock);

  // 摄像头流（1）开着一帧不收尾，静默超时：只该记到 stream 1 头上。
  MediaHeader camera = MakeHeader(700, 0, 4, true);
  camera.stream_id = 1;
  const std::vector<std::uint8_t> payload = Payload(0x33, 32);
  CHECK_EQ(assembler.OnPacket(camera, MakeSpan(payload.data(), payload.size())).status,
           AssemblyStatus::Incomplete);
  clock.AdvanceUs(121000);
  (void)assembler.PollNack(clock.NowUs());  // 超时结算发生在 Pump 上，不是靠时间自己走
  CHECK_EQ(assembler.drop_counters().timeout, static_cast<std::uint64_t>(1));
  CHECK_EQ(assembler.drop_counters(1).timeout, static_cast<std::uint64_t>(1));
  CHECK_EQ(assembler.drop_counters(0).timeout, static_cast<std::uint64_t>(0));

  // 桌面流（0）分片数超上限：只记到 stream 0 的 overflow 上。
  MediaHeader too_many = MakeHeader(701, 0, static_cast<std::uint16_t>(DefaultConfig().max_fragments + 1), false);
  const AssemblyResult dropped = assembler.OnPacket(too_many, MakeSpan(payload.data(), payload.size()));
  CHECK_EQ(dropped.status, AssemblyStatus::Dropped);
  CHECK_EQ(dropped.reason, DropReason::Overflow);
  CHECK_EQ(dropped.stream_id, static_cast<std::uint8_t>(0));
  CHECK_EQ(assembler.drop_counters(0).overflow, static_cast<std::uint64_t>(1));
  CHECK_EQ(assembler.drop_counters(1).overflow, static_cast<std::uint64_t>(0));

  // 未知流没有归属：只进全量，不进任何一路。
  MediaHeader unknown = MakeHeader(702, 0, 1, false);
  unknown.stream_id = 7;
  CHECK_EQ(assembler.OnPacket(unknown, MakeSpan(payload.data(), payload.size())).reason,
           DropReason::UnknownStream);
  CHECK_EQ(assembler.drop_counters().stream, static_cast<std::uint64_t>(1));
  CHECK_EQ(assembler.drop_counters(0).stream, static_cast<std::uint64_t>(0));
  CHECK_EQ(assembler.drop_counters(1).stream, static_cast<std::uint64_t>(0));

  // 全量等于各路之和（未知流除外）：这条断言挡住「单路记了、全量漏记」这类漂移。
  CHECK_EQ(assembler.drop_counters().timeout,
           assembler.drop_counters(0).timeout + assembler.drop_counters(1).timeout);
  CHECK_EQ(assembler.drop_counters().overflow,
           assembler.drop_counters(0).overflow + assembler.drop_counters(1).overflow);
}
