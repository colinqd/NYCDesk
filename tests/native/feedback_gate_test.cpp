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
//   * 本端在途积压超过链路 250ms → 不忽略，evidence_kind=backlog。

#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/media/feedback_gate.hpp"
#include "nycdesk/media/backlog_budget.hpp"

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
  CHECK_EQ(gate.evidence, 0u);
}

TEST(feedback_gate_static_skip_window_has_no_evidence) {
  FeedbackGateInput input;
  input.skipped_in_window = 30;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(gate.ignore);
  CHECK(std::string(gate.reason) == "static_skip");
  CHECK_EQ(gate.evidence, 0u);
}

TEST(feedback_gate_idle_receiver_without_submissions_is_ignored) {
  FeedbackGateInput input;
  input.idle_ms = 900;
  input.lost_frames = 2;   // 老客户端会在这条窗口里报"超时丢帧"
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(gate.ignore);
  CHECK(std::string(gate.reason) == "rx_idle");
  CHECK_EQ(gate.evidence, 0u);
}

TEST(feedback_gate_active_stream_passes_loss_through) {
  FeedbackGateInput input = Streaming();
  input.lost_frames = 3;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(!gate.ignore);
  CHECK(gate.reason == nullptr);
  CHECK_EQ(gate.evidence, 3u);
}

TEST(feedback_gate_active_stream_without_loss_reports_zero) {
  FeedbackGateInput input = Streaming();
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(!gate.ignore);
  CHECK_EQ(gate.evidence, 0u);
}

TEST(feedback_gate_backlog_below_budget_is_not_evidence) {
  // 发送侧证据是"在途视频折成链路时间"的毫秒数，阈值来自 media/backlog_budget.hpp。
  // **不写字面量 250**：那个数与被控端「还收不收新帧」的预算共用一个符号，两边一起动；
  // 写死 250 的旧版本测的只是"自己那一份"——把共享常量改成 300 之后两边行为都变了，它照样绿。
  constexpr std::uint32_t budget = nycdesk::media::kVideoBacklogBudgetMs;
  FeedbackGateInput input = Streaming();
  input.video_backlog_ms = budget - 1;
  CHECK_EQ(GateFeedback(input).evidence, 0u);
  input.video_backlog_ms = budget;
  const FeedbackGateResult backed = GateFeedback(input);
  CHECK(!backed.ignore);
  CHECK_EQ(backed.evidence, budget);
  // evidence_kind 是 const char*，没证据时是 nullptr；CHECK 不中断用例，所以必须先短路再构造
  // —— 否则「判据没给出证据」会崩在 std::string(nullptr) 上，红的样子变成 terminate。
  CHECK(backed.evidence_kind != nullptr && std::string(backed.evidence_kind) == "backlog");
}

TEST(feedback_gate_static_state_hides_backlog) {
  // 静止态仍然先判：我们本来就只发心跳，这一拍积压多少都跟我们自己的节奏无关。
  FeedbackGateInput input = Streaming();
  input.static_active = true;
  input.video_backlog_ms = 900;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(gate.ignore);
  CHECK_EQ(gate.evidence, 0u);
}

TEST(feedback_gate_reported_loss_outweighs_backlog_in_kind) {
  // 两路都有时以客户端回报的序号跳空定性（那是链路真的吃了帧），积压只是旁证。
  FeedbackGateInput input = Streaming();
  input.lost_frames = 1;
  input.video_backlog_ms = 5000;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(!gate.ignore);
  CHECK_EQ(gate.evidence, 1u);
  CHECK(gate.evidence_kind != nullptr && std::string(gate.evidence_kind) == "loss");
}

TEST(feedback_gate_idle_below_threshold_does_not_hide_real_loss) {
  // 100ms 的空闲在 10fps 下是正常的帧间隔：不许把它当"没在发"，否则真丢包会被洗掉。
  FeedbackGateInput input = Streaming();
  input.idle_ms = 100;
  input.lost_frames = 4;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(!gate.ignore);
  CHECK_EQ(gate.evidence, 4u);
}

// NYCD-321 F2：画面实质上静止时，样本一律无信息（reason=static_freeze）。
//
// 现场（2026-12-21，10 分钟静止桌面）：`video_static enter/leave` 534 行（脏区 0.08% 屏的
// 光标就能让静止判定退出），而进出之间到达的样本带着"我们没在发"的假象 ——
// `fb_rx … backlog_ms=9705`（上一拍实收 67 kbps 折算出来的）→ `adaptive step=bitrate
// from=3200 to=1700 reason=loss`，10 分钟 55 次步进，桌面一动不动。
//
// 为什么这条不能靠 static_active 兜住：那 55 次步进全部发生在 static_active=false 的样本上。
TEST(feedback_gate_content_static_freezes_even_with_backlog) {
  FeedbackGateInput input = Streaming();
  input.static_active = false;   // 静止判定刚被一小块脏区打断
  input.content_static = true;   // 但画面在用户眼里没变
  input.video_backlog_ms = 9705; // 现场那条样本的折算值
  input.lost_frames = 0;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(gate.ignore);
  CHECK(gate.reason != nullptr && std::string(gate.reason) == "static_freeze");
  CHECK_EQ(gate.evidence, 0u);
}

TEST(feedback_gate_content_change_resumes_adaptation) {
  // 正对照：画面真的变了（content_static=false）时，积压证据照旧生效 ——
  // 冻结只许在"没变"的时候生效，否则真拥塞会被一起冻掉。
  FeedbackGateInput input = Streaming();
  input.content_static = false;
  input.video_backlog_ms = 900;
  const FeedbackGateResult gate = GateFeedback(input);
  CHECK(!gate.ignore);
  CHECK_EQ(gate.evidence, 900u);
}
