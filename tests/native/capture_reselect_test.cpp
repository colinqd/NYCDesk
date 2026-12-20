// 捕获重探策略用例：阈值、候选顺序、以及「<2s 恢复」这条预算本身。
//
// 预算用例不是修辞：它把「阈值 3」与 FaultBackoff 的退避窗口绑在一起，谁改了默认退避
// （250 → 更大）这条用例就会红 —— 那正是 NYCD-322 里「重建 160 次、12 分钟黑屏」的成因。

#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/capture_ladder.hpp"
#include "nycdesk/common/capture_reselect.hpp"
#include "nycdesk/common/fault_backoff.hpp"

namespace {

using nycdesk::CaptureLevel;
using nycdesk::CaptureReselectDue;
using nycdesk::CaptureReselectOrder;
using nycdesk::CaptureReselectPolicy;
using nycdesk::FakeClock;
using nycdesk::FaultBackoff;
using nycdesk::FaultBackoffPolicy;

const std::vector<CaptureLevel> kWindowsLadder = {CaptureLevel::WgcDisplay,
                                                  CaptureLevel::DxgiDuplication,
                                                  CaptureLevel::GdiDesktop};

}  // namespace

TEST(capture_reselect_due_after_threshold) {
  const CaptureReselectPolicy policy;
  CHECK(!CaptureReselectDue(policy, 0));
  CHECK(!CaptureReselectDue(policy, 1));
  CHECK(!CaptureReselectDue(policy, 2));
  CHECK(CaptureReselectDue(policy, 3));
  CHECK(CaptureReselectDue(policy, 40));
}

// 重探顺序 = 阶梯原顺序，当前级挪到最后：WGC+DXGI 同时坏时不许在两者之间振荡，
// 也不许让 GDI 永远轮不到（人审 325 的 low）。
TEST(capture_reselect_order_puts_current_last) {
  const std::vector<CaptureLevel> from_dxgi =
      CaptureReselectOrder(kWindowsLadder, CaptureLevel::DxgiDuplication);
  CHECK_EQ(from_dxgi.size(), static_cast<std::size_t>(3));
  CHECK(from_dxgi[0] == CaptureLevel::WgcDisplay);
  CHECK(from_dxgi[1] == CaptureLevel::GdiDesktop);
  CHECK(from_dxgi[2] == CaptureLevel::DxgiDuplication);

  // 顶端失败 → 先试次选，最后才回头试自己（而不是「没有候选」）。
  const std::vector<CaptureLevel> from_wgc =
      CaptureReselectOrder(kWindowsLadder, CaptureLevel::WgcDisplay);
  CHECK_EQ(from_wgc.size(), static_cast<std::size_t>(3));
  CHECK(from_wgc[0] == CaptureLevel::DxgiDuplication);
  CHECK(from_wgc[1] == CaptureLevel::GdiDesktop);
  CHECK(from_wgc[2] == CaptureLevel::WgcDisplay);
}

// 当前级不在阶梯里（锁屏共享的 LockScreen、或阶梯只有一档）：整条阶梯都是候选，
// 且**不补**一个不在阶梯里的级别 —— 它本来就不该被重试。
TEST(capture_reselect_order_keeps_whole_ladder_when_current_unknown) {
  const std::vector<CaptureLevel> all =
      CaptureReselectOrder(kWindowsLadder, CaptureLevel::LockScreen);
  CHECK_EQ(all.size(), kWindowsLadder.size());
  CHECK_EQ(CaptureReselectOrder({}, CaptureLevel::WgcDisplay).size(), static_cast<std::size_t>(0));
  const std::vector<CaptureLevel> single =
      CaptureReselectOrder({CaptureLevel::WgcDisplay}, CaptureLevel::WgcDisplay);
  CHECK_EQ(single.size(), static_cast<std::size_t>(1));
  CHECK(single[0] == CaptureLevel::WgcDisplay);
}

// 「解锁后 <2s 自己回画面」：按 30fps 每帧都失败，第三次重建（= 重探）落在预算内。
TEST(capture_reselect_budget_under_two_seconds) {
  FakeClock clock;
  FaultBackoff backoff(FaultBackoffPolicy{}, clock);
  const CaptureReselectPolicy policy;
  std::uint32_t elapsed_us = 0;
  const std::uint32_t frame_us = 33333;
  bool reselected = false;
  for (int frame = 0; frame < 300 && !reselected; ++frame) {
    if (backoff.NoteFault() && CaptureReselectDue(policy, backoff.attempts())) {
      reselected = true;
      break;
    }
    clock.AdvanceMs(frame_us / 1000u);
    elapsed_us += frame_us;
  }
  CHECK(reselected);
  CHECK(elapsed_us < 2000000u);
}
