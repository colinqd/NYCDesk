// 帧亮度均值/标准差（NYCD-352 F-10）：lock_helper_win.cpp 的 MeasureFrameStats 抽成纯逻辑后钉住。
//
// 判据的意义：全黑帧的均值与「暗但有内容」的锁屏可能一样（现场 0.02 vs 16.05），
// 标准差才分得开（2.09 vs 27.33）。反向验证：把 spread 恒置 0 或去掉子采样，下面用例变红。

#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/unlock/frame_stats.hpp"

namespace {

using nycdesk::unlock::FrameStats;
using nycdesk::unlock::IsBlackFrameFailure;
using nycdesk::unlock::MeasureFrameStats;

std::uint32_t Gray(std::uint8_t value) {
  return 0xFF000000u | (static_cast<std::uint32_t>(value) << 16) |
         (static_cast<std::uint32_t>(value) << 8) | value;
}

}  // namespace

TEST(unlock_frame_stats_black_frame_has_zero_spread) {
  std::vector<std::uint32_t> black(64 * 64, Gray(0));
  const FrameStats stats = MeasureFrameStats(black.data(), 64, 64);
  CHECK(stats.mean < 0.001);
  CHECK(stats.spread < 0.001);
  // 空输入不崩，返回 0。
  const FrameStats empty = MeasureFrameStats(nullptr, 0, 0);
  CHECK(empty.mean == 0.0);
  CHECK(empty.spread == 0.0);
}

TEST(unlock_frame_stats_content_frame_has_spread) {
  // 左半黑右半白：均值 127.5、标准差 127.5 —— 与全黑帧的 spread=0 明确分开。
  std::vector<std::uint32_t> split(64 * 64, Gray(0));
  for (std::size_t index = 0; index < split.size(); ++index) {
    if (index % 64 >= 32) {
      split[index] = Gray(255);
    }
  }
  const FrameStats stats = MeasureFrameStats(split.data(), 64, 64);
  CHECK(stats.mean > 127.0 && stats.mean < 128.0);
  CHECK(stats.spread > 127.0 && stats.spread < 128.0);
  // 均匀灰：均值 128、标准差 0（不是「有内容」）。
  std::vector<std::uint32_t> gray(64 * 64, Gray(128));
  const FrameStats flat = MeasureFrameStats(gray.data(), 64, 64);
  CHECK(flat.mean > 127.9 && flat.mean < 128.1);
  CHECK(flat.spread < 0.001);
}

TEST(unlock_frame_stats_subsamples_large_frames) {
  // 128x64 = 8192 像素 > 4096：步长 = 2，只采偶数下标。偶数下标全白、奇数下标全黑时，
  // 采到的全是白 → mean=255、spread=0；若改成逐像素统计，mean 会变成 127.5。
  std::vector<std::uint32_t> alternating(128 * 64, Gray(0));
  for (std::size_t index = 0; index < alternating.size(); index += 2) {
    alternating[index] = Gray(255);
  }
  const FrameStats stats = MeasureFrameStats(alternating.data(), 128, 64);
  CHECK(stats.mean > 254.9);
  CHECK(stats.spread < 0.001);
}

// 全黑帧判据只在普通桌面上生效（NYCD-352 F-10）：安全桌面上 BitBlt 必然全黑，不是故障。
TEST(unlock_frame_stats_black_frame_failure_ignores_secure_desktop) {
  CHECK(IsBlackFrameFailure(0.0, /*secure_desktop=*/false, 3.0));
  CHECK(!IsBlackFrameFailure(0.0, /*secure_desktop=*/true, 3.0));
  CHECK(!IsBlackFrameFailure(3.0, /*secure_desktop=*/false, 3.0));
  CHECK(!IsBlackFrameFailure(27.0, /*secure_desktop=*/false, 3.0));
}
