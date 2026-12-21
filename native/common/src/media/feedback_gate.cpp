#include "nycdesk/media/feedback_gate.hpp"

#include "nycdesk/media/backlog_budget.hpp"

namespace nycdesk {
namespace media {
namespace {

/** 客户端"整帧都没收到"多久才算"我们没在发"（见 rx_idle 那条判据）。 */
constexpr std::uint32_t kIdleEvidenceMs = 500;
/**
 * 在途视频折成链路时间到多少毫秒才算拥塞证据。
 *
 * 与 host_runner 的积压预算是**同一个数**，定义在 media/backlog_budget.hpp：那边用它决定
 * "还收不收新帧"，这边用它决定"这个样本算不算拥塞"。两个数不相等时的现场是"我们在丢帧，
 * 而判定说不算拥塞" —— 两边各自的日志都正常，只有把两个数放在一起才看得出来。
 */
constexpr std::uint32_t kBacklogEvidenceMs = kVideoBacklogBudgetMs;
}  // namespace

FeedbackGateResult GateFeedback(const FeedbackGateInput& input) noexcept {
  FeedbackGateResult result;

  // 1) 静止态：我们没在发帧，样本里的一切（实收低、丢帧）都是我们自己的节奏。
  //    这一条**先判且不看丢包**——现场漏网的那条样本正是"带着 loss 的静止样本"。
  if (input.static_active) {
    result.ignore = true;
    result.reason = "static_state";
    return result;
  }

  // 1b) 画面实质上静止（NYCD-321 F2）：静止判定被一小块脏区（光标/插入符）打断的那几拍，
  //     样本里的"实收低"仍然是我们自己少发造成的 —— 而 `video_backlog_ms` 是用**上一拍的
  //     实收速率**折算的，静止期这个速率会塌到 1–5 kbps，于是任何一点在途积压都折成几秒，
  //     被当成拥塞证据。现场 10 分钟 55 次步进就是这么来的（桌面一动不动）。
  //     冻结而不是"少判一次"：静止期间目标一个字节都不许动，画面真的变了才恢复。
  if (input.content_static) {
    result.ignore = true;
    result.reason = "static_freeze";
    return result;
  }

  // 2) 静止跳帧窗口：本窗口有跳过帧、没发过帧、也没丢帧/积压 → 显然不含链路信息。
  //    这条比"静止态"窄，覆盖的是刚从静止态出来、state 还没翻的那一拍。
  if (input.submitted_in_window == 0 && input.skipped_in_window > 0 && input.lost_frames == 0) {
    result.ignore = true;
    result.reason = "static_skip";
    return result;
  }

  // 3) 本窗口一帧都没发出去：没有可拥塞的东西。客户端报的丢帧是它自己那边的事
  //    （我们停发导致组帧超时、解码跟不上、在飞预算溢出），不许据此降档。
  //    500ms 是判据的分界：正常 10fps 的帧间隔是 100ms，连续半个窗口没收到整帧
  //    只可能是我们没发。
  if (input.submitted_in_window == 0 && input.idle_ms >= kIdleEvidenceMs) {
    result.ignore = true;
    result.reason = "rx_idle";
    return result;
  }

  // 4) 只有本窗口真的发过帧，证据才有意义；否则恒为 0。
  //
  // 两类证据，谁先非 0 就用谁：客户端序号跳空（链路真的吃了帧）/ 本端在途积压
  // （我们产出的比链路送得出去的多）。**实测码率不在其中** —— 内容便宜时编码器发不满
  // 目标码率，那不是链路问题（2026-12-03 现场）。
  if (input.submitted_in_window > 0) {
    if (input.lost_frames > 0) {
      result.evidence = input.lost_frames;
      result.evidence_kind = "loss";
    } else if (input.video_backlog_ms >= kBacklogEvidenceMs) {
      result.evidence = input.video_backlog_ms;
      result.evidence_kind = "backlog";
    }
  }
  return result;
}

}  // namespace media
}  // namespace nycdesk
