// 反馈样本的"要不要当真"判定（2026-11-30 P0：静止桌面被降成 200 kbps）。
//
// 现场：用户报「静止桌面自动由清晰变为模糊」，手机面板 `1080p · 4.3fps · 7kbps /
// 目标码率 200 kbps`。宿主日志：
//   adaptive sample_ignored reason=static_skip skipped=18 recv_kbps=643   ← 正确忽略
//   adaptive sample_ignored reason=static_skip skipped=58 recv_kbps=20    ← 正确忽略
//   adaptive step=bitrate from=300 to=200 reason=loss measured_kbps=2     ← 漏网，降档
//
// 两层原因：
//   1. 客户端把"我们本来就没发"的空闲期也算进了 lost_frames（见 client_runner 的修正）；
//   2. 宿主的忽略规则只覆盖「有跳过帧且**无丢包**且队列为空」的样本 —— 一旦样本里带着
//      loss，它就当成真拥塞。可静止状态下我们每秒只发一帧心跳，客户端那边一次组帧超时
//      就能让它报 loss，而那不是链路的问题。
//
// 所以判定收敛成两条，顺序有意义：
//   * **静止态一律无信息**：我们没在发帧，收到的"实收/丢帧"测量的是我们自己的节奏
//     （reason=static_state）。这条先判，不看任何丢包数字 —— 用户要的就是"静止时目标码率
//     不许跟着掉"。
//   * **本窗口一帧都没发出去 = 没有可拥塞的东西**：客户端报的丢帧只可能是它自己那边
//     （组帧超时/解码跟不上/我们停发）造成的，一律不算链路证据（reason=rx_idle）。
//   * **只有本窗口真的发过帧，loss 才算拥塞证据**：从静止恢复的那一秒里，客户端可能还在
//     报上一条静止样本的丢帧，不能拿它降档。
//
// 2026-12-03 现场（「边缘拖动画面会糊」）第二轮：**"实测码率低"不是拥塞证据**。链路好、
// 只是内容便宜（只有一个光标在动）时，编码器本来就发不满目标码率，此时 controlled 把
// 8000 一路按到 1200 kbps，画面糊成一团，而客户端与宿主两侧一个字节都没丢。所以证据只认
// 三条**发送侧看得见**的事实：
//   * 客户端报的序号跳空（真丢帧）；
//   * 发送队列积压（≥2 条 = 已经有东西写不出去，与 host_runner 的丢帧判据同一口径）；
//   * 本端因队列满而丢掉的帧，且一秒内 ≥3 帧（一颗 IDR 的写队列抖动会瞬时超阈值，
//     那种不算拥塞；≥3 帧/秒意味着"我们产出的东西已经送不出去了"）。
// 实测码率仍会进控制器（决定"降多少"），但不再决定"降不降"。
//
// 这份判定抽成纯函数，是为了能在没有编码器、没有网络的地方被单测钉住（会话层只做接线）。

#ifndef NYCDESK_MEDIA_FEEDBACK_GATE_HPP_
#define NYCDESK_MEDIA_FEEDBACK_GATE_HPP_

#include <cstdint>

namespace nycdesk {
namespace media {

/** 一个反馈样本的上下文（全部由会话层从自己的计数器里取，不来自网络）。 */
struct FeedbackGateInput {
  /** 采集侧当前是否处于静止跳帧态。 */
  bool static_active{false};
  /** 本窗口被静止跳帧跳过多少次（用于识别"我们在主动少发"）。 */
  std::uint64_t skipped_in_window{0};
  /** 本窗口真的把帧交给编码器/发送的次数。0 = 我们没在发。 */
  std::uint64_t submitted_in_window{0};
  /** 客户端报的丢帧数。 */
  std::uint32_t lost_frames{0};
  /**
   * 本窗口里因"通道发送队列满"而丢掉的最新帧数（会话层的 frames_dropped_stale 差分）。
   *
   * 这是**发送侧**最直接的拥塞证据：帧已经编码好、就差写进通道，而队列 ≥2 条（约 1.7 KB）
   * 说明写不出去。客户端序号跳空要靠对方配合才会报，队列积压是我们自己就看得见的。
   */
  std::uint64_t dropped_stale_in_window{0};
  /**
   * 发送队列里压着的**消息条数**（被控端自己的积压，比客户端回报更早暴露问题）。
   *
   * 不是帧数：一次 SendMessage 加一，一条 1080p 的 IDR 约 141 条（channel.hpp 的
   * ChannelStats::send_queue_messages）。它在这里只当"链路里还有东西没写出去"的证据下限，
   * 不与 lost_frames（帧）做单位换算 —— 换算需要 MTU 假设，那种数字一旦漂移没人看得出来。
   */
  std::uint32_t queue_messages{0};
  /** 客户端回报的「一帧整帧都没收到」的时长（毫秒）。0 = 老客户端没这个字段。 */
  std::uint32_t idle_ms{0};
};

struct FeedbackGateResult {
  /** true = 这个样本不含链路信息，调用方必须忽略（不许喂给自适应控制器）。 */
  bool ignore{false};
  /** 忽略原因；nullptr = 没忽略。取值 "static_state" / "static_skip" / "rx_idle"。 */
  const char* reason{nullptr};
  /** 修正后的丢帧证据：本窗口没发过帧时恒为 0。 */
  std::uint32_t lost_evidence{0};
};

FeedbackGateResult GateFeedback(const FeedbackGateInput& input) noexcept;

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_FEEDBACK_GATE_HPP_
