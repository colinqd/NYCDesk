// 反馈样本要不要当真的判定（suite: feedback_gate）。
//
// 现场（2026-11-30）：用户报「静止桌面自动由清晰变模糊」，手机面板 `目标码率 200 kbps`。
// 宿主日志里 `adaptive step=bitrate from=300 to=200 reason=loss measured_kbps=2` —— 一条
// 静止样本被当成拥塞。判据错了不会崩溃，只会让人每天看着画面变糊，所以必须在这里钉死：
//
// 覆盖矩阵：
//   * 静止态 + 有丢帧 → 仍然忽略（reason=static_state）——这正是现场漏网的那种样本；
//   * 静止跳帧窗口（跳过>0、没发帧、无丢帧无积压）→ 忽略（reason=static_skip）；
//   * 本窗口一帧没发、客户端报长时间没收到整帧 → 忽略（reason=rx_idle）；
//   * 本窗口发过帧且客户端报丢帧 → 不忽略，丢帧作为证据透传；
//   * 本窗口发过帧但没丢帧 → 不忽略，证据为 0（不能凭空造丢包）；
//   * 队列积压比客户端回报更早暴露问题 → 证据取两者的较大值。

#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/media/feedback_gate.hpp"

namespace {

using nycdesk::media::FeedbackGateInput;
using nycdesk::media::FeedbackGateResult;
using nycdesk::media::GateFeedback;

FeedbackGateInput Streaming() {
  FeedbackGateInput input;
  input.static_active = false;
  input.submitted_in_window = 30;
  return input;
}

}  // namespace

TEST(feedback_gate_static_state_ignores_even_with_loss) {
  FeedbackGateInput input = Streaming();
  input.static_active = true;
  input.skipped_in_window = 18;
  input.lost_frames = 4;   // 现场那条漏网样本就是这个形状
  input.idle_ms = 900;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(gate.ignore);
  CHECK(std::string(gate.reason) == "static_state");
  CHECK_EQ(gate.lost_evidence, 0u);
}

TEST(feedback_gate_static_skip_window_has_no_evidence) {
  FeedbackGateInput input;
  input.skipped_in_window = 30;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(gate.ignore);
  CHECK(std::string(gate.reason) == "static_skip");
  CHECK_EQ(gate.lost_evidence, 0u);
}

TEST(feedback_gate_idle_receiver_without_submissions_is_ignored) {
  FeedbackGateInput input;
  input.idle_ms = 900;
  input.lost_frames = 2;   // 老客户端会在这条窗口里报"超时丢帧"
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(gate.ignore);
  CHECK(std::string(gate.reason) == "rx_idle");
  CHECK_EQ(gate.lost_evidence, 0u);
}

TEST(feedback_gate_active_stream_passes_loss_through) {
  FeedbackGateInput input = Streaming();
  input.lost_frames = 3;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(!gate.ignore);
  CHECK(gate.reason == nullptr);
  CHECK_EQ(gate.lost_evidence, 3u);
}

TEST(feedback_gate_active_stream_without_loss_reports_zero) {
  FeedbackGateInput input = Streaming();
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(!gate.ignore);
  CHECK_EQ(gate.lost_evidence, 0u);
}

TEST(feedback_gate_stale_drops_need_a_burst) {
  // 本端因通道写不出去而丢帧，是**发送侧**能自己看见的拥塞证据（2026-12-03）。
  // 阈值存在的理由：一颗 1080p 的 IDR 有 141 条消息，写队列在那一瞬间超 2 条是常态，
  // 拿那一下当拥塞会让健康链路每 2 秒被降一档。一秒里丢 ≥3 帧才是"产出的东西送不出去"。
  FeedbackGateInput input = Streaming();
  input.dropped_stale_in_window = 1;
  CHECK_EQ(GateFeedback(input).lost_evidence, 0u);
  input.dropped_stale_in_window = 2;
  CHECK_EQ(GateFeedback(input).lost_evidence, 0u);
  input.dropped_stale_in_window = 3;
  const FeedbackGateResult burst = GateFeedback(input);
  CHECK(!burst.ignore);
  CHECK_EQ(burst.lost_evidence, 3u);
}

TEST(feedback_gate_single_queued_message_is_not_backlog) {
  // 队列里压着 1 条是"正在写"，不是积压。旧判据把 ≥1 条都算证据，与 host_runner 里
  // "≥2 条才丢帧"的同一事实用了两个阈值 —— 两处必须对齐（这里是被测的那一处）。
  FeedbackGateInput input = Streaming();
  input.queue_messages = 1;
  CHECK_EQ(GateFeedback(input).lost_evidence, 0u);
  input.queue_messages = 2;
  CHECK_EQ(GateFeedback(input).lost_evidence, 2u);
}

TEST(feedback_gate_static_state_hides_stale_drops) {
  // 静止态仍然先判：我们本来就只发心跳，这一拍丢不丢帧与我们自己的节奏无关。
  FeedbackGateInput input = Streaming();
  input.static_active = true;
  input.dropped_stale_in_window = 9;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(gate.ignore);
  CHECK_EQ(gate.lost_evidence, 0u);
}

TEST(feedback_gate_queue_backlog_outweighs_reported_loss) {
  FeedbackGateInput input = Streaming();
  input.lost_frames = 1;
  input.queue_messages = 5;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(!gate.ignore);
  CHECK_EQ(gate.lost_evidence, 5u);
}

TEST(feedback_gate_idle_below_threshold_does_not_hide_real_loss) {
  // 100ms 的空闲在 10fps 下是正常的帧间隔：不许把它当"没在发"，否则真丢包会被洗掉。
  FeedbackGateInput input = Streaming();
  input.idle_ms = 100;
  input.lost_frames = 4;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(!gate.ignore);
  CHECK_EQ(gate.lost_evidence, 4u);
}
