// 发送侧硬码率上限（suite: bitrate_budget）。
//
// 为什么要在这个类上钉死：MS 软编在不可压内容上根本不执行码控（NYCD-128 实测，target 8000
// 实发 20137 kbps；换 CBR / 改 max / 加 buffer / 改 QP 逐字节相同），于是"实际发出去多少"
// 只剩这一处可以钉住。它错了不会崩，只会让 `--bitrate` 变成一句空话——而那正是用户报的
// "拥塞时降码率整条链失效"。
//
// 覆盖矩阵：
//   * kbps=0 → 不限（CLI 没给值时不参与纠正）；
//   * cap = 目标的 115%（任务书口径）；
//   * 任意 1 秒滑动窗口放行的字节 ≤ cap（这是"实际码率不得超过 1.15×"的可测形式）；
//   * 单帧比整秒预算还大（低码率下的 IDR）：窗口空着放行一次，窗口非空拒绝；
//   * 降目标后窗口清空：旧目标用掉的额度不许结转到新的低目标上；
//   * 静默 1 秒之后额度回到满额（窗口真的在滑动，不是只增不减）。

#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/media/bitrate_budget.hpp"

namespace {

using nycdesk::media::BitrateBudget;
using nycdesk::media::kBudgetOvershootPercent;

constexpr std::uint32_t kFrameMs = 33;   // 30fps 的一拍

/** 按 30fps 的节拍跑一秒，每帧请求 frame_bytes，返回这一秒实际放行的总字节。 */
std::uint64_t SimulateSecond(BitrateBudget* budget, std::uint64_t start_ms,
                             std::uint32_t frame_bytes) {
  std::uint64_t admitted = 0;
  for (int frame = 0; frame < 30; ++frame) {
    const std::uint64_t now_ms = start_ms + static_cast<std::uint64_t>(frame) * kFrameMs;
    if (budget->TryAdmit(now_ms, frame_bytes)) {
      budget->Commit(now_ms, frame_bytes);
      admitted += frame_bytes;
    }
  }
  return admitted;
}

std::uint64_t CapBytes(std::uint32_t kbps) {
  return static_cast<std::uint64_t>(kbps) * kBudgetOvershootPercent / 100u * 1000u / 8u;
}

}  // namespace

TEST(bitrate_budget_zero_means_unlimited) {
  BitrateBudget budget(0);
  CHECK(budget.unlimited());
  CHECK_EQ(budget.cap_kbps(), 0u);
  for (int frame = 0; frame < 100; ++frame) {
    CHECK(budget.TryAdmit(static_cast<std::uint64_t>(frame) * kFrameMs, 1u << 20));
  }
}

TEST(bitrate_budget_cap_is_target_times_115_percent) {
  BitrateBudget budget(8000);
  CHECK(!budget.unlimited());
  CHECK_EQ(budget.cap_kbps(), 8000u * kBudgetOvershootPercent / 100u);   // 9200
  BitrateBudget small(400);
  CHECK_EQ(small.cap_kbps(), 460u);
}

TEST(bitrate_budget_one_second_window_never_exceeds_cap) {
  // 目标 1000 kbps → 每秒 143750 字节。请求 12000 字节/帧（≈12 帧/秒能过）。
  const std::uint32_t kbps = 1000;
  const std::uint64_t cap = CapBytes(kbps);
  BitrateBudget budget(kbps);
  std::uint64_t total = 0;
  for (int second = 0; second < 6; ++second) {
    const std::uint64_t start_ms = static_cast<std::uint64_t>(second) * 1000u;
    const std::uint64_t window = SimulateSecond(&budget, start_ms, 12000);
    CHECK(window <= cap);
    total += window;
  }
  // 「永远拒绝」也满足上面那条（空即是静），所以必须同时证明它真的发出了东西，
  // 而且稳定态下不欠发：6 秒至少发到 5 秒的量。
  CHECK(total > 0u);
  CHECK(total >= cap * 5u);
}

TEST(bitrate_budget_oversize_frame_needs_an_empty_window) {
  // 1080p 的一颗 IDR 在 400 kbps 下就是"比整秒预算还大"：窗口空着放行一次，
  // 紧接着的同一颗必须被拒（否则"比一整秒还大"就成了永久免罚条件）。
  BitrateBudget budget(400);   // 每秒 57500 字节
  CHECK(budget.TryAdmit(0, 90000));
  budget.Commit(0, 90000);
  CHECK(!budget.TryAdmit(10, 90000));
  // 一秒之后窗口过期，再一颗 IDR 又可以放行（关键帧不能永远发不出去）。
  CHECK(budget.TryAdmit(1100, 90000));
}

TEST(bitrate_budget_lowering_target_clears_old_credit) {
  BitrateBudget budget(8000);
  CHECK(budget.TryAdmit(0, 600000));
  budget.Commit(0, 600000);
  budget.SetTargetKbps(700);
  CHECK_EQ(budget.target_kbps(), 700u);
  // 700 kbps 的窗口是 100625 字节：降档后不许再按 8000 花掉的字节算账。
  CHECK_EQ(budget.available_bytes(0), CapBytes(700));
  CHECK(budget.TryAdmit(0, 50000));
  budget.Commit(0, 50000);
  CHECK_EQ(budget.available_bytes(0), CapBytes(700) - 50000u);
}

TEST(bitrate_budget_window_slides_after_a_second) {
  BitrateBudget budget(1000);
  CHECK(budget.TryAdmit(0, 100000));
  budget.Commit(0, 100000);
  CHECK(budget.available_bytes(0) < CapBytes(1000));
  // 1000ms 之后那 100000 字节过期：额度回到满额（证明窗口在滑，不是只增不减）。
  CHECK_EQ(budget.available_bytes(1000), CapBytes(1000));
}
