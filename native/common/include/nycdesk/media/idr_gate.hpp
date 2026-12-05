// 「按需 IDR 请求该怎么处置」—— 从 host_runner 的 lambda 里提出来的**纯函数**（NYCD-150）。
//
// 为什么必须提出来（不只是为了干净）：这条判据有两个独立的失效方向，而它在宿主里只能靠
// 起一个真会话 + 真编码器才碰得到 —— 实际结果是它从来没被单独钉过。两个方向：
//
//   ① 雪崩（原设计要挡的那个）：丢帧 → 请求 IDR → IDR 大几十倍 → 更丢。挡法是"上一颗
//      IDR 之后 30 帧内又丢包就不再发" + "500ms 内合并成一颗"。
//   ② 闩死（NYCD-150 现场）：静止桌面上根本不可能有 30 帧 —— 一屏不动的画面里
//      `frames_since_idr` 永远是 1，于是"30 帧内又丢包"这条**永远成立**，对端每秒一次的
//      恢复请求被**永久**压掉，对端就停在黑屏上。症状与 peer_picture.hpp 头注释里那条一样：
//      主机的三层指标（capture_black / video_static / capture_degraded）全绿，因为从主机
//      的角度看它"什么都没做错"——它只是把一个信号永久吞掉了。
//
// 判据改成"只有在我们**有证据这颗 IDR 到了对端**时才退避"：用 `peer_recv_frames` 在两次
// IDR 之间的增量为证。对端一帧都没收到 → 再发一颗正是它需要的；对端收到了还在要 → 那才
// 是雪崩，退避。老客户端（rev 18 之前）不发反馈，`peer_feedback_seen=false`，行为与改前
// 逐字节相同。
//
// ⚠ 这里只回答"该不该把请求交给编码器"，不回答"这一帧要不要发出去"：后者是 host_runner 的
// 静止闸门，两者必须同时成立 IDR 才真的上路（所以 forced_keyframe_pending 也是 must_send
// 的一项）。

#ifndef NYCDESK_MEDIA_IDR_GATE_HPP_
#define NYCDESK_MEDIA_IDR_GATE_HPP_

#include <cstdint>

namespace nycdesk {
namespace media {

/** 一次按需 IDR 请求的全部输入（都是宿主本来就有的事实，没有一个为它新造）。 */
struct IdrRequestInput {
  bool bypass_gate{false};              // 可视区输出尺寸变化：编码器刚被重配，必须无条件给
  std::uint64_t now_us{0};
  std::uint64_t last_on_demand_us{0};   // 上一颗**被答应**的按需 IDR 时刻（0 = 从没有过）
  std::uint64_t frames_since_idr{0};    // 距上一颗 IDR 已经交出去的帧数
  std::uint64_t tx_frames{0};           // 本会话累计交出去的帧数
  bool peer_feedback_seen{false};       // 对端发过 video_feedback（rev 18+ 才会说话）
  std::uint64_t peer_recv_frames{0};    // 对端累计收到的完整帧数（自报）
  std::uint64_t peer_recv_at_last_idr{0};  // 上一颗 IDR 那一刻的对端累计值
};

enum class IdrVerdict {
  Allow,    // 交给编码器
  Merge,    // 500ms 内又来了一个：合并成上一颗
  Backoff,  // 上一颗 IDR 之后又很快出问题：继续发只会更糟
};

/** 500ms：一颗 IDR 的传输时间量级，比它更密的请求应该合并。 */
inline constexpr std::uint64_t kIdrMergeWindowUs = 500000ull;
/** 30 帧：一颗 IDR 之后至少隔这么多帧，才值得怀疑"上一颗有没有用"。 */
inline constexpr std::uint64_t kIdrBackoffFrames = 30ull;
/**
 * 1s：拿不到"这颗 IDR 到底到没到对端"的证据时的最小间隔。
 *
 * 没有证据 ≠ 有证据表明它没用。老客户端（rev 18 之前）根本不发反馈，而它发来的
 * keyframe_request 是**它自己**说"我没有画面"的唯一出口 —— 把这条信号按"没有证据"丢掉的
 * 代价是对端永久黑屏。所以这里不退避，只把节奏从 500ms 放到 1s：既保证对端迟早能恢复，
 * 又把最坏情况夹在每秒一颗 IDR 的量级（1080p 约 80KB ≈ 640kbps），不会把链路压垮。
 */
inline constexpr std::uint64_t kIdrNoEvidenceRepeatUs = 1000000ull;

inline IdrVerdict DecideIdrRequest(const IdrRequestInput& in) noexcept {
  if (in.bypass_gate) {
    return IdrVerdict::Allow;
  }
  const bool have_last = in.last_on_demand_us != 0 && in.now_us > in.last_on_demand_us;
  const std::uint64_t since_last_us = have_last ? in.now_us - in.last_on_demand_us : 0;
  if (have_last && since_last_us < kIdrMergeWindowUs) {
    return IdrVerdict::Merge;
  }
  // 退避要有**证据**：上一颗 IDR 之后对端确实收到了东西（自报累计值涨了），却还是很快就
  // 又要。那才是"再发一颗只会更糟"的雪崩形状。
  //
  // 改前的判据只看 `frames_since_idr < 30`：静止桌面上这个数永远是 1，于是"证据"恒成立、
  // 对端被永久压掉（NYCD-150 现场）。帧数少有两种完全相反的成因 —— 画面没变（发不出去是
  // 对的）与对端没收到（再发一颗正是它要的）。**不可观测的量不能当判据**，所以换成对端自报。
  if (in.frames_since_idr < kIdrBackoffFrames && have_last && in.tx_frames > 0) {
    const bool peer_progress_since_idr =
        in.peer_feedback_seen && in.peer_recv_frames > in.peer_recv_at_last_idr;
    if (peer_progress_since_idr) {
      return IdrVerdict::Backoff;
    }
    if (since_last_us < kIdrNoEvidenceRepeatUs) {
      return IdrVerdict::Merge;
    }
  }
  return IdrVerdict::Allow;
}

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_IDR_GATE_HPP_
