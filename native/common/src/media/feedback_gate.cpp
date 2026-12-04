#include "nycdesk/media/feedback_gate.hpp"

namespace nycdesk {
namespace media {
namespace {

/** 客户端"整帧都没收到"多久才算"我们没在发"（见 rx_idle 那条判据）。 */
constexpr std::uint32_t kIdleEvidenceMs = 500;
/** 发送队列压着的消息条数到多少才算"写不出去了"（与 host_runner 的丢帧判据同一口径）。 */
constexpr std::uint32_t kQueueBacklogMessages = 2;
/** 一秒内因队列满丢掉的帧数到多少才算拥塞（一颗 IDR 的写队列抖动不算）。 */
constexpr std::uint64_t kStaleDropEvidenceFrames = 3;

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

  // 2) 静止跳帧窗口：本窗口有跳过帧、没发过帧、也没丢帧/积压 → 显然不含链路信息。
  //    这条比"静止态"窄，覆盖的是刚从静止态出来、state 还没翻的那一拍。
  if (input.submitted_in_window == 0 && input.skipped_in_window > 0 &&
      input.lost_frames == 0 && input.queue_messages == 0) {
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

  // 4) 只有本窗口真的发过帧，丢帧才是拥塞证据；否则恒为 0。
  //
  // 三条证据取最大：客户端序号跳空 / 发送队列积压 / 本端因队列满丢帧。**实测码率不在其中**
  // —— 内容便宜时编码器发不满目标码率，那不是链路问题（2026-12-03 现场）。
  if (input.submitted_in_window > 0) {
    std::uint32_t evidence = input.lost_frames;
    if (input.queue_messages >= kQueueBacklogMessages && input.queue_messages > evidence) {
      evidence = input.queue_messages;
    }
    if (input.dropped_stale_in_window >= kStaleDropEvidenceFrames) {
      const std::uint32_t stale = input.dropped_stale_in_window > 0xFFFFFFFFull
                                      ? 0xFFFFFFFFu
                                      : static_cast<std::uint32_t>(input.dropped_stale_in_window);
      if (stale > evidence) {
        evidence = stale;
      }
    }
    result.lost_evidence = evidence;
  }
  return result;
}

}  // namespace media
}  // namespace nycdesk
