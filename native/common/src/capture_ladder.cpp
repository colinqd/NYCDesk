// 捕获回退阶梯实现。

#include "nycdesk/common/capture_ladder.hpp"

namespace nycdesk {
namespace {

// 回退阶梯里「最后一级」的判据只覆盖 Windows 那四档：X11Shm 不属于这条链
// （Linux 平台层自己决定用不用 SHM，见 CaptureLevel 的注释），所以这里不跟着改。
constexpr std::int32_t kLastLevel = static_cast<std::int32_t>(CaptureLevel::GdiDesktop);

std::uint8_t SaturatingIncrement(std::uint8_t value) noexcept {
  return value == 0xFF ? value : static_cast<std::uint8_t>(value + 1);
}

}  // namespace

const char* CaptureLevelName(CaptureLevel level) noexcept {
  switch (level) {
    case CaptureLevel::WgcDisplay:
      return "wgc_display";
    case CaptureLevel::DxgiDuplication:
      return "dxgi_duplication";
    case CaptureLevel::WgcWindow:
      return "wgc_window";
    case CaptureLevel::GdiDesktop:
      return "gdi_desktop";
    case CaptureLevel::X11Shm:
      return "x11_shm";
    case CaptureLevel::LockScreen:
      return "lock_screen";
  }
  return "unknown";
}

CaptureLadder::CaptureLadder(LadderPolicy policy, SwitchFn switch_fn, EventFn event_fn, Clock& clock)
    : policy_(policy),
      switch_fn_(std::move(switch_fn)),
      event_fn_(std::move(event_fn)),
      clock_(clock) {}

void CaptureLadder::Reset() noexcept {
  level_ = CaptureLevel::WgcDisplay;
  black_streak_ = 0;
  init_fail_streak_ = 0;
  switches_ = 0;
  last_switch_us_ = 0;
  has_switched_ = false;
  last_init_attempt_us_ = 0;
  has_init_attempt_ = false;
  exhausted_ = false;
  // peer_locked_ 刻意**不**重置：锁屏是会话级事实，Reset 只重置「阶梯自己的状态机」。
  // 把它一起清掉会出现「换显示器后把锁屏黑帧当故障」的误降级。
}

void CaptureLadder::SetPeerLocked(bool locked) noexcept {
  if (peer_locked_ == locked) {
    return;
  }
  peer_locked_ = locked;
  if (!locked) {
    // 解锁：锁屏期间攒下的黑帧计数不能带到正常会话，否则解锁第一帧就降级。
    black_streak_ = 0;
  }
}

LadderAction CaptureLadder::TryAdvance(std::uint64_t now_us, std::uint32_t streak) {
  // 1.5s 防抖：窗口内不再切换，但**不清零** streak —— 否则每来一帧就被清零，永远等不到降级。
  if (has_switched_) {
    const std::uint64_t window_us = static_cast<std::uint64_t>(policy_.min_ms_between_switches) * 1000u;
    if (now_us < last_switch_us_ + window_us) {
      return LadderAction::Keep;
    }
  }

  const std::int32_t next = static_cast<std::int32_t>(level_) + 1;
  if (next > kLastLevel) {
    exhausted_ = true;
    return LadderAction::GiveUp;
  }

  const CaptureLevel target = static_cast<CaptureLevel>(next);
  if (target == CaptureLevel::GdiDesktop && !policy_.allow_gdi_final) {
    exhausted_ = true;
    return LadderAction::GiveUp;
  }

  // 失败重试冷却（QA F5）：失败不消耗成功切换的 1.5s 防抖，但也不能每帧重试。
  // 冷却期内直接返回 RetrySameLevel，**不调用** switch_fn —— 每次调用都是一次真实的
  // Initialize（创建 D3D 设备 / WGC 对象），高频重试会把 GPU 驱动拖进重试风暴。
  if (has_init_attempt_) {
    const std::uint64_t cooldown_us = static_cast<std::uint64_t>(policy_.min_ms_between_init_attempts) * 1000u;
    if (now_us < last_init_attempt_us_ + cooldown_us) {
      return LadderAction::RetrySameLevel;
    }
  }

  if (switch_fn_) {
    last_init_attempt_us_ = now_us;
    has_init_attempt_ = true;
    const Status status = switch_fn_(target);
    if (!IsOk(status)) {
      // 目标级别起不来：留在原级别，让上层重试同一目标（不能假装切成功了）。
      init_fail_streak_ = SaturatingIncrement(init_fail_streak_);
      return LadderAction::RetrySameLevel;
    }
  }

  const CaptureLevel from = level_;
  level_ = target;
  black_streak_ = 0;
  init_fail_streak_ = 0;
  // 只有**成功**才更新切换时间（F5 的核心：失败不能把防抖窗口往前推）。
  last_switch_us_ = now_us;
  has_switched_ = true;
  exhausted_ = false;
  ++switches_;

  if (event_fn_) {
    event_fn_(LadderEvent{from, target, streak});
  }
  return LadderAction::SwitchLevel;
}

LadderAction CaptureLadder::Report(CaptureVerdict verdict) {
  const std::uint64_t now_us = clock_.NowUs();

  switch (verdict) {
    case CaptureVerdict::Content:
      // 画面回来了：清零计数并解除放弃标记（恢复路径必须能自愈）。
      black_streak_ = 0;
      init_fail_streak_ = 0;
      exhausted_ = false;
      return LadderAction::Keep;

    case CaptureVerdict::Black:
      if (peer_locked_) {
        // 对端锁屏：黑是预期画面，不算故障、不计 streak、不切换（QA F8）。
        return LadderAction::Keep;
      }
      [[fallthrough]];

    case CaptureVerdict::NoFrame:
      if (exhausted_) {
        return LadderAction::GiveUp;
      }
      // NoFrame 与 Black 共用同一条计数：收不到帧比黑帧更严重，不应更宽容。
      black_streak_ = SaturatingIncrement(black_streak_);
      if (black_streak_ < policy_.black_frames_to_fallback) {
        return LadderAction::Keep;
      }
      return TryAdvance(now_us, black_streak_);

    case CaptureVerdict::InitFailed:
      if (exhausted_) {
        return LadderAction::GiveUp;
      }
      init_fail_streak_ = SaturatingIncrement(init_fail_streak_);
      if (init_fail_streak_ < policy_.max_init_failures_per_level) {
        return LadderAction::RetrySameLevel;
      }
      return TryAdvance(now_us, init_fail_streak_);
  }
  return LadderAction::Keep;
}

}  // namespace nycdesk
