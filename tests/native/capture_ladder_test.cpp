// B2 捕获回退阶梯单测：四个级别、1.5s 防抖、GiveUp、streak 归零。
//
// 全部用 FakeClock，不 sleep —— 回退策略是「长稳能不能活」的核心逻辑，
// 时间相关的用例一旦 flaky，评审就再也不会信它。

#include <cstdint>
#include <memory>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/capture_ladder.hpp"

namespace {

using nycdesk::CaptureLevel;
using nycdesk::CaptureVerdict;
using nycdesk::LadderAction;
using nycdesk::LadderEvent;
using nycdesk::LadderPolicy;

// 测试夹具：把 Clock / SwitchFn / EventFn 都换成可观测、可注入的版本。
struct Rig {
  nycdesk::FakeClock clock;
  nycdesk::Status switch_status{nycdesk::Status::Ok};
  std::vector<CaptureLevel> targets;
  std::vector<LadderEvent> events;
  std::unique_ptr<nycdesk::CaptureLadder> ladder;

  explicit Rig(LadderPolicy policy = LadderPolicy{}) {
    ladder = std::make_unique<nycdesk::CaptureLadder>(
        policy,
        [this](CaptureLevel target) {
          targets.push_back(target);
          return switch_status;
        },
        [this](const LadderEvent& event) { events.push_back(event); }, clock);
  }

  // 连喂 count 帧某个判定。
  void Feed(CaptureVerdict verdict, int count) {
    for (int index = 0; index < count; ++index) {
      ladder->Report(verdict);
    }
  }
};

}  // namespace

TEST(capture_ladder_content_keeps_level) {
  Rig rig;
  CHECK_EQ(rig.ladder->Report(CaptureVerdict::Content), LadderAction::Keep);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::WgcDisplay);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(0));
  CHECK(!rig.ladder->exhausted());
  CHECK(rig.targets.empty());
}

TEST(capture_ladder_seven_black_frames_keep_level) {
  Rig rig;
  rig.Feed(CaptureVerdict::Black, 7);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::WgcDisplay);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(0));
}

TEST(capture_ladder_eighth_black_frame_switches_level) {
  Rig rig;
  rig.Feed(CaptureVerdict::Black, 8);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::DxgiDuplication);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(1));
  CHECK_EQ(rig.targets.size(), static_cast<std::size_t>(1));
  CHECK_EQ(rig.events.size(), static_cast<std::size_t>(1));
  CHECK_EQ(rig.events[0].from, CaptureLevel::WgcDisplay);
  CHECK_EQ(rig.events[0].to, CaptureLevel::DxgiDuplication);
  CHECK_EQ(rig.events[0].streak, static_cast<std::uint32_t>(8));
}

TEST(capture_ladder_no_frame_counts_like_black) {
  Rig rig;
  rig.Feed(CaptureVerdict::NoFrame, 8);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::DxgiDuplication);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(1));
}

TEST(capture_ladder_debounce_blocks_second_switch_within_1500ms) {
  Rig rig;
  rig.Feed(CaptureVerdict::Black, 8);  // t=0 切到 DXGI
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(1));

  rig.clock.AdvanceMs(100);
  rig.Feed(CaptureVerdict::Black, 8);  // 仍在窗口内
  CHECK_EQ(rig.ladder->current(), CaptureLevel::DxgiDuplication);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(1));

  rig.clock.AdvanceMs(1400);  // 累计 1500ms，窗口刚好打开
  CHECK_EQ(rig.ladder->Report(CaptureVerdict::Black), LadderAction::SwitchLevel);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::WgcWindow);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(2));
}

TEST(capture_ladder_content_resets_black_streak) {
  Rig rig;
  rig.Feed(CaptureVerdict::Black, 7);
  CHECK_EQ(rig.ladder->Report(CaptureVerdict::Content), LadderAction::Keep);
  rig.Feed(CaptureVerdict::Black, 7);  // 若 streak 没清零，这里就会切
  CHECK_EQ(rig.ladder->current(), CaptureLevel::WgcDisplay);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(0));
}

TEST(capture_ladder_init_failures_retry_then_switch) {
  LadderPolicy policy;
  policy.max_init_failures_per_level = 2;
  Rig rig(policy);
  CHECK_EQ(rig.ladder->Report(CaptureVerdict::InitFailed), LadderAction::RetrySameLevel);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::WgcDisplay);
  CHECK_EQ(rig.ladder->Report(CaptureVerdict::InitFailed), LadderAction::SwitchLevel);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::DxgiDuplication);
}

TEST(capture_ladder_switch_fn_failure_retries_same_level) {
  Rig rig;
  rig.switch_status = nycdesk::Status::NotSupported;
  rig.Feed(CaptureVerdict::Black, 8);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::WgcDisplay);  // 切源失败就不许假装切了
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(0));
  CHECK(rig.events.empty());
  CHECK_EQ(rig.targets.size(), static_cast<std::size_t>(1));
}

TEST(capture_ladder_gdi_failure_gives_up) {
  Rig rig;
  rig.Feed(CaptureVerdict::Black, 8);  // → DXGI
  rig.clock.AdvanceMs(1600);
  rig.Feed(CaptureVerdict::Black, 8);  // → WGC 窗口
  rig.clock.AdvanceMs(1600);
  rig.Feed(CaptureVerdict::Black, 8);  // → GDI
  CHECK_EQ(rig.ladder->current(), CaptureLevel::GdiDesktop);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(3));

  rig.clock.AdvanceMs(1600);
  rig.Feed(CaptureVerdict::Black, 8);  // GDI 之后还会黑 → 放弃
  CHECK(rig.ladder->exhausted());
  CHECK_EQ(rig.ladder->Report(CaptureVerdict::Black), LadderAction::GiveUp);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::GdiDesktop);
}

TEST(capture_ladder_gdi_disabled_gives_up_earlier) {
  LadderPolicy policy;
  policy.allow_gdi_final = false;
  Rig rig(policy);
  rig.Feed(CaptureVerdict::Black, 8);  // → DXGI
  rig.clock.AdvanceMs(1600);
  rig.Feed(CaptureVerdict::Black, 8);  // → WGC 窗口
  rig.clock.AdvanceMs(1600);
  rig.Feed(CaptureVerdict::Black, 8);  // 想切 GDI，但策略禁止 → 放弃
  CHECK_EQ(rig.ladder->current(), CaptureLevel::WgcWindow);
  CHECK(rig.ladder->exhausted());
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(2));
}

TEST(capture_ladder_content_recovers_after_give_up) {
  LadderPolicy policy;
  policy.allow_gdi_final = false;
  Rig rig(policy);
  rig.Feed(CaptureVerdict::Black, 8);  // → DXGI
  rig.clock.AdvanceMs(1600);
  rig.Feed(CaptureVerdict::Black, 8);  // → WGC 窗口
  rig.clock.AdvanceMs(1600);
  rig.Feed(CaptureVerdict::Black, 8);  // 想切 GDI 但策略禁止 → 放弃
  CHECK(rig.ladder->exhausted());
  // 画面回来了：必须能自愈，否则一次误判就永久放弃。
  CHECK_EQ(rig.ladder->Report(CaptureVerdict::Content), LadderAction::Keep);
  CHECK(!rig.ladder->exhausted());
}

TEST(capture_ladder_reset_returns_to_first_level) {
  Rig rig;
  rig.Feed(CaptureVerdict::Black, 8);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::DxgiDuplication);
  rig.ladder->Reset();
  CHECK_EQ(rig.ladder->current(), CaptureLevel::WgcDisplay);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(0));
  CHECK(!rig.ladder->exhausted());
}

TEST(capture_ladder_level_names_are_stable) {
  CHECK_EQ(std::string(nycdesk::CaptureLevelName(CaptureLevel::WgcDisplay)), std::string("wgc_display"));
  CHECK_EQ(std::string(nycdesk::CaptureLevelName(CaptureLevel::DxgiDuplication)),
           std::string("dxgi_duplication"));
  CHECK_EQ(std::string(nycdesk::CaptureLevelName(CaptureLevel::WgcWindow)), std::string("wgc_window"));
  CHECK_EQ(std::string(nycdesk::CaptureLevelName(CaptureLevel::GdiDesktop)), std::string("gdi_desktop"));
}

// ---------------------------------------------------------------------------
// 切源失败的重试冷却（QA F5）与锁屏暂停（QA F8）
// ---------------------------------------------------------------------------

TEST(capture_ladder_switch_failure_backoff_limits_init_attempts) {
  // 目标级别起不来时，第一版每来一帧都会重新调一次 switch_fn（30fps → 每秒 30 次
  // WGC/DXGI Initialize）。冷却窗 500ms 内必须一次都不调。
  LadderPolicy policy;
  policy.max_init_failures_per_level = 1;  // 每次 InitFailed 都直接尝试切源
  policy.min_ms_between_init_attempts = 500;
  Rig rig(policy);
  rig.switch_status = nycdesk::Status::NotSupported;

  // t=0：第 1 次尝试（失败）
  CHECK_EQ(rig.ladder->Report(CaptureVerdict::InitFailed), LadderAction::RetrySameLevel);
  CHECK_EQ(rig.targets.size(), static_cast<std::size_t>(1));

  // t=0：冷却中，不调 switch_fn
  CHECK_EQ(rig.ladder->Report(CaptureVerdict::InitFailed), LadderAction::RetrySameLevel);
  CHECK_EQ(rig.targets.size(), static_cast<std::size_t>(1));

  // t=499ms：仍在冷却中
  rig.clock.AdvanceMs(499);
  CHECK_EQ(rig.ladder->Report(CaptureVerdict::InitFailed), LadderAction::RetrySameLevel);
  CHECK_EQ(rig.targets.size(), static_cast<std::size_t>(1));

  // t=500ms：冷却结束，第 2 次尝试
  rig.clock.AdvanceMs(1);
  CHECK_EQ(rig.ladder->Report(CaptureVerdict::InitFailed), LadderAction::RetrySameLevel);
  CHECK_EQ(rig.targets.size(), static_cast<std::size_t>(2));

  // t=1000ms：第 3 次尝试。整段共 3 次调用，远少于喂进去的帧数。
  rig.clock.AdvanceMs(500);
  rig.ladder->Report(CaptureVerdict::InitFailed);
  CHECK_EQ(rig.targets.size(), static_cast<std::size_t>(3));

  // 全程没有一次「假装切成功」
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(0));
  CHECK_EQ(rig.ladder->current(), CaptureLevel::WgcDisplay);
  CHECK(rig.events.empty());
}

TEST(capture_ladder_switch_failure_does_not_consume_switch_debounce) {
  // 冷却（500ms）比防抖（1500ms）短：失败后 600ms 就能再试，但 1500ms 内不许「成功切换」两次。
  LadderPolicy policy;
  policy.min_ms_between_init_attempts = 500;
  Rig rig(policy);

  rig.switch_status = nycdesk::Status::NotSupported;
  rig.Feed(CaptureVerdict::Black, 8);  // 第 1 次尝试失败
  rig.clock.AdvanceMs(600);
  rig.switch_status = nycdesk::Status::Ok;  // 目标级别此时起得来
  rig.Feed(CaptureVerdict::Black, 8);       // 冷却已过 → 真的切过去
  CHECK_EQ(rig.ladder->current(), CaptureLevel::DxgiDuplication);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(1));

  // 成功之后立刻再喂 8 帧：1500ms 防抖必须挡住第二次切换。
  rig.Feed(CaptureVerdict::Black, 8);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::DxgiDuplication);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(1));
}

TEST(capture_ladder_peer_locked_pauses_black_counting) {
  // 锁屏画面本来就是黑的：20 帧黑不能触发降级（QA F8）。
  Rig rig;
  rig.ladder->SetPeerLocked(true);
  CHECK(rig.ladder->peer_locked());
  for (int index = 0; index < 20; ++index) {
    CHECK_EQ(rig.ladder->Report(CaptureVerdict::Black), LadderAction::Keep);
  }
  CHECK_EQ(rig.ladder->current(), CaptureLevel::WgcDisplay);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(0));
  CHECK(rig.targets.empty());

  // 解锁清 streak：之后的第 8 帧才切换（若锁屏期间的 20 帧还留着，第 1 帧就会切）。
  rig.ladder->SetPeerLocked(false);
  CHECK(!rig.ladder->peer_locked());
  rig.Feed(CaptureVerdict::Black, 7);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(0));
  rig.Feed(CaptureVerdict::Black, 1);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::DxgiDuplication);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(1));
}

TEST(capture_ladder_peer_locked_still_counts_missing_frames) {
  // 「一帧都没有」与锁屏无关：采集链路挂了必须照样降级，不能被锁屏状态一起豁免。
  Rig rig;
  rig.ladder->SetPeerLocked(true);
  rig.Feed(CaptureVerdict::NoFrame, 8);
  CHECK_EQ(rig.ladder->current(), CaptureLevel::DxgiDuplication);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(1));
}

TEST(capture_ladder_reset_keeps_lock_state) {
  // Reset 只重置阶梯自己的状态机：锁屏是会话级事实，重置后不能把黑帧又当故障。
  Rig rig;
  rig.ladder->SetPeerLocked(true);
  rig.Feed(CaptureVerdict::Black, 8);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(0));
  rig.ladder->Reset();
  CHECK(rig.ladder->peer_locked());
  rig.Feed(CaptureVerdict::Black, 8);
  CHECK_EQ(rig.ladder->switches(), static_cast<std::uint32_t>(0));
}
