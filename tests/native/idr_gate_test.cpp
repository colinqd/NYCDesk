// 按需 IDR 闸门的判据回归（NYCD-150）。
//
// 现场（2026-12-05）：对端停在「PARTIAL：等待远端 H.264 画面」（= 一帧都没解开），每秒
// 发一次 `session.keyframe_request`；宿主把这些请求**全部**压成 `keyframe_suppressed
// reason=backoff`，因为一屏不动的画面里 `frames_since_idr` 永远是 1，而"30 帧内又出问题"
// 这条判据在静止桌面上恒成立 —— 于是对端永久黑屏，而主机的三层指标（capture_black /
// video_static / capture_degraded）全绿。
//
// 五条用例各自钉一件事：
//   1. 从没有过 IDR → 第一个请求必须答应（改前也对，这里钉住"不要修成永远退避"）；
//   2. 500ms 内又来 → 合并（雪崩防线的前半，必须留着）；
//   3. **静止桌面 + 对端一帧没收到 + 每秒请求** → 不许闩死（改前：9 次全 Backoff）；
//   4. 对端确实在收、却还在 30 帧内要 → 仍然退避（雪崩防线的后半，必须留着）；
//   5. 老客户端（不发反馈）→ 与改前逐字节相同（不发反馈 = 拿不到证据 = 沿用旧判据）。
//
// 为什么这些用例能红：第 3 条在改前必然 Backoff —— 它的输入就是现场那一组数。

#include <cstdint>
#include <cstdio>

#include "mini_test.hpp"
#include "nycdesk/media/idr_gate.hpp"

namespace {

using nycdesk::media::DecideIdrRequest;
using nycdesk::media::IdrRequestInput;
using nycdesk::media::IdrVerdict;

const char* VerdictName(IdrVerdict verdict) {
  switch (verdict) {
    case IdrVerdict::Allow:
      return "Allow";
    case IdrVerdict::Merge:
      return "Merge";
    case IdrVerdict::Backoff:
      return "Backoff";
  }
  return "?";
}

// 现场形态：会话里只发过 2 帧（首帧 + 一颗按需 IDR），之后桌面不动。
IdrRequestInput StaticDesktop(std::uint64_t now_us) {
  IdrRequestInput in;
  in.now_us = now_us;
  in.last_on_demand_us = 1000000ull;  // 1s 那颗已经被答应过
  in.frames_since_idr = 1;            // 那颗 IDR 之后只交出过 1 帧
  in.tx_frames = 2;
  in.peer_feedback_seen = true;
  in.peer_recv_frames = 0;            // 对端自报"一帧都没收到"
  in.peer_recv_at_last_idr = 0;
  return in;
}

}  // namespace

TEST(idr_gate_first_request_is_allowed) {
  IdrRequestInput in;  // 全场默认：从没有过 IDR
  in.now_us = 500000;
  in.tx_frames = 1;
  in.frames_since_idr = 1;
  CHECK(DecideIdrRequest(in) == IdrVerdict::Allow);
}

TEST(idr_gate_merges_within_window) {
  IdrRequestInput in;
  in.now_us = 1200000;
  in.last_on_demand_us = 1000000;  // 200ms 前刚答应过一颗
  in.frames_since_idr = 12;
  in.tx_frames = 13;
  in.peer_feedback_seen = true;
  in.peer_recv_frames = 40;
  in.peer_recv_at_last_idr = 30;
  CHECK(DecideIdrRequest(in) == IdrVerdict::Merge);
}

// 改前红：静止桌面上"30 帧内"永远成立 → 每一次请求都被 Backoff，对端永久黑屏。
TEST(idr_gate_static_desktop_does_not_latch_forever) {
  std::uint32_t allowed = 0;
  std::uint32_t backoff = 0;
  // 对端每秒请求一次，共 9 次（8 秒），期间桌面一动不动、对端一帧没收到。
  for (std::uint32_t index = 0; index < 9; ++index) {
    const IdrRequestInput in = StaticDesktop(2000000ull + static_cast<std::uint64_t>(index) * 1000000ull);
    const IdrVerdict verdict = DecideIdrRequest(in);
    std::printf("  tick=%u verdict=%s\n", index, VerdictName(verdict));
    if (verdict == IdrVerdict::Allow) {
      ++allowed;
    } else if (verdict == IdrVerdict::Backoff) {
      ++backoff;
    }
  }
  // 每秒一次的节奏应当被**全部**答应（速率窗口是 500ms，1s 间隔不在窗口里）。
  CHECK_EQ(allowed, static_cast<std::uint32_t>(9));
  CHECK_EQ(backoff, static_cast<std::uint32_t>(0));
}

// 雪崩防线必须留着：对端确实收到了上一颗 IDR 之后的帧，却还在 30 帧内要 → 退避。
TEST(idr_gate_backs_off_when_idr_was_delivered_and_still_needed) {
  IdrRequestInput in;
  in.now_us = 3000000;
  in.last_on_demand_us = 1000000;
  in.frames_since_idr = 5;
  in.tx_frames = 20;
  in.peer_feedback_seen = true;
  in.peer_recv_frames = 60;       // 对端收到了（从 40 涨到 60）
  in.peer_recv_at_last_idr = 40;
  CHECK(DecideIdrRequest(in) == IdrVerdict::Backoff);
}

// 对端自己说"我的解码器没有参考帧"（Recovery，COL-264）：帧计数不再是证据。
//
// 现场（2026-12-11）：锁屏销毁 Surface → 新的解码器从零起解 → 它请求 IDR。而闸门拿"对端
// 自报收到过帧"当"上一颗 IDR 生效"的证据，那几帧正是在**没有解码器**时收到的。静止桌面上
// `frames_since_idr` 永远到不了 30，于是之后每一次请求都被 Backoff —— 与上一段同一个闩死
// 形状，只是换了条假证据。这里的输入就是现场那一组数。
TEST(idr_gate_peer_needs_reference_is_not_latched_by_frame_progress) {
  std::uint32_t allowed = 0;
  for (std::uint32_t index = 0; index < 6; ++index) {
    IdrRequestInput in;
    in.now_us = 2000000ull + static_cast<std::uint64_t>(index) * 1000000ull;  // 每秒一次
    in.last_on_demand_us = 1500000ull;
    in.frames_since_idr = 2;         // 静止桌面：这颗 IDR 之后只交出过 2 帧
    in.tx_frames = 16;
    in.peer_feedback_seen = true;
    in.peer_recv_frames = 12;        // 对端收到了（但是它没有解码器，一帧也解不开）
    in.peer_recv_at_last_idr = 0;
    in.peer_needs_reference = true;  // 对端明说：我要的是参考帧
    const IdrVerdict verdict = DecideIdrRequest(in);
    std::printf("  tick=%u verdict=%s\n", index, VerdictName(verdict));
    if (verdict == IdrVerdict::Allow) {
      ++allowed;
    }
  }
  // ★ 红点：只按 peer_recv_frames 判时，这 6 次全是 Backoff（对端永久黑屏）。
  CHECK_EQ(allowed, static_cast<std::uint32_t>(6));
}

// 合并窗口仍然优先："对端要参考帧"不等于"可以风暴"。500ms 内的第二条请求照旧合并 ——
// 这条防线在 COL-264 的修法里没被打开，也不许被打开。
TEST(idr_gate_peer_needs_reference_still_merges_within_window) {
  IdrRequestInput in;
  in.now_us = 1200000;
  in.last_on_demand_us = 1000000;  // 200ms 前刚答应过一颗
  in.frames_since_idr = 2;
  in.tx_frames = 16;
  in.peer_feedback_seen = true;
  in.peer_recv_frames = 12;
  in.peer_recv_at_last_idr = 0;
  in.peer_needs_reference = true;
  CHECK(DecideIdrRequest(in) == IdrVerdict::Merge);
}

// 老客户端（rev 18 之前不发 feedback）：拿不到"这颗 IDR 到没到"的证据。**不退避**（它发来的
// keyframe_request 是它自己说"我没有画面"的唯一出口），但节奏放到 1s —— 既保证它迟早恢复，
// 又把最坏情况夹在每秒一颗 IDR 的量级。
TEST(idr_gate_without_feedback_does_not_latch_but_is_rate_limited) {
  IdrRequestInput in;
  in.now_us = 1200000;  // 200ms 前刚答应过一颗：再要就是 Merge
  in.last_on_demand_us = 1000000;
  in.frames_since_idr = 5;
  in.tx_frames = 20;
  in.peer_feedback_seen = false;
  in.peer_recv_frames = 0;
  in.peer_recv_at_last_idr = 0;
  CHECK(DecideIdrRequest(in) == IdrVerdict::Merge);

  in.now_us = 3000000;  // 2s 之后还在要：必须给
  CHECK(DecideIdrRequest(in) == IdrVerdict::Allow);
}

// 可视区输出尺寸变了：编码器刚被重配，解码器的参考帧与新几何不匹配，压掉就是长时间黑屏。
TEST(idr_gate_viewport_resize_bypasses) {
  IdrRequestInput in;
  in.bypass_gate = true;
  in.now_us = 1100000;  // 100ms 前刚有一颗
  in.last_on_demand_us = 1000000;
  in.frames_since_idr = 0;
  in.tx_frames = 30;
  CHECK(DecideIdrRequest(in) == IdrVerdict::Allow);
}
