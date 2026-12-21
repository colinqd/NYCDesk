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
// 两条**发送侧看得见**的事实：
//   * 客户端报的序号跳空（真丢帧）；
//   * 本端在途视频超过「链路 250ms 的量」（我们产出的比链路送得出去的多）。
// 实测码率仍会进控制器（决定"降多少"），但不再决定"降不降"。
//
// 2026-12-04（NYCD-129）把"发送侧积压"这条判据换了两次口径，两次都是同一个教训：
// **判据必须是可观测的事实，不能是"应该能观测到的事实"。**
//   * 原判据「通道发送队列 >= 2 条消息」：生产路径上恒为 0 —— 采样点在 Tick 之后，而 Tick
//     已经把整个发送缓冲同步写完并清零了（实测 29/29 个样本 queue=0）。删掉。
//   * 中间那版「一秒内因积压丢掉 >= 3 帧」：它随抓帧能力一起塌 —— 链路把会话循环堵住时，
//     一秒只抓得到 2-3 帧，"丢了几帧/秒"永远过不了 3 的阈值（实测限速 14 秒里
//     frames_dropped_stale 只有 0-1）。改成"在途积压折成毫秒"这个**状态量**，
//     它不依赖这一秒恰好抓了几帧。
//
// 这份判定抽成纯函数，是为了能在没有编码器、没有网络的地方被单测钉住（会话层只做接线）。

#ifndef NYCDESK_MEDIA_FEEDBACK_GATE_HPP_
#define NYCDESK_MEDIA_FEEDBACK_GATE_HPP_

#include <cstdint>

namespace nycdesk {
namespace media {

/**
 * 「画面实质上静止」的脏区上限（占整帧面积的比例，NYCD-321 F2）。
 *
 * 会话层拿它把 `FrameChangeDetector` 的脏区统计翻成 [FeedbackGateInput::content_static]：
 * 离开静止时脏区小于它 → 画面在用户眼里没变（光标/插入符/托盘小动效），自适应继续冻结。
 *
 * 2% 的依据是现场那 10 分钟的脏区分布：光标移动 0.08%–1.7%（`dirty_bbox=32x16@720,448`、
 * `208x128@688,336`），而换窗口/滚动/打字整行都在 2% 以上。判据放在这里而不是会话层，
 * 是因为"多大算没变"与"样本要不要当真"是同一个判断的两半，分两处写迟早会不一致。
 */
inline constexpr double kContentStaticDirtyRatio = 0.02;

/** 一个反馈样本的上下文（全部由会话层从自己的计数器里取，不来自网络）。 */
struct FeedbackGateInput {
  /** 采集侧当前是否处于静止跳帧态。 */
  bool static_active{false};
  /**
   * 画面**实质上静止**（NYCD-321 F2）：静止态本身，或最近一次"离开静止"的脏区小到
   * 只可能是光标/插入符/托盘小动效。
   *
   * 为什么它与 [static_active] 是两个字段：静止判定会因为一小块脏区反复进出（现场 10 分钟
   * 534 行 `video_static enter/leave`，脏区 32x16@720,448 = 0.08% 屏），而进出之间到达的
   * 反馈样本仍然带着"我们没在发"的假象 —— 实测 10 分钟 55 次 `adaptive step`（3200↔1700
   * kbps、30↔15↔10 fps），桌面一动不动。静止态期间目标必须冻结，**变化才恢复**。
   */
  bool content_static{false};
  /** 本窗口被静止跳帧跳过多少次（用于识别"我们在主动少发"）。 */
  std::uint64_t skipped_in_window{0};
  /** 本窗口真的把帧交给编码器/发送的次数。0 = 我们没在发。 */
  std::uint64_t submitted_in_window{0};
  /** 客户端报的丢帧数。 */
  std::uint32_t lost_frames{0};
  /**
   * 本拍**在途视频**折成链路时间是多少毫秒（会话层：视频道积压字节 ÷ 链路实测速率）。
   *
   * 这是发送侧最直接的拥塞证据，而且是**状态**不是速率：它不依赖这一秒恰好抓了几帧
   * （抓几帧本身受链路拖累，用"丢了几帧/秒"当判据会随抓帧能力一起塌下去，见
   * reports/NYCD-129.md §2）。客户端序号跳空要等对方回报，积压是本端当场就看得见的。
   * 0 = 速率未知（会话刚开始），此时不判。
   */
  std::uint32_t video_backlog_ms{0};
  /** 客户端回报的「一帧整帧都没收到」的时长（毫秒）。0 = 老客户端没这个字段。 */
  std::uint32_t idle_ms{0};
};

struct FeedbackGateResult {
  /** true = 这个样本不含链路信息，调用方必须忽略（不许喂给自适应控制器）。 */
  bool ignore{false};
  /** 忽略原因；nullptr = 没忽略。取值 "static_state" / "static_skip" / "rx_idle"。 */
  const char* reason{nullptr};
  /**
   * 拥塞证据：0 = 没有，非 0 = 有。数值只用于日志（单位随来源：帧或毫秒），
   * 控制器只判 0 / 非 0 —— 混着两种单位还去比大小，是 2026-12-04 删掉的那条判据犯的错。
   */
  std::uint32_t evidence{0};
  /** 证据来自哪一类："loss"（客户端序号跳空）或 "backlog"（本端在途积压）。 */
  const char* evidence_kind{nullptr};
};

FeedbackGateResult GateFeedback(const FeedbackGateInput& input) noexcept;

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_FEEDBACK_GATE_HPP_
