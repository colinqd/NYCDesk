// 帧变化检测（静止判定）用例。
//
// 这里钉住的都是**产品级判据**，不是实现细节：
//   ① 逐像素噪声不能让静止检测失效（整帧哈希那一版正是死在这里）；
//   ② 单像素闪烁不该换来一整帧（脏块阈值）；
//   ③ 真实内容变化必须立刻恢复出帧，并给出宏块对齐的脏区；
//   ④ 基线跟着**发送**走，不跟着采集走（跳过的帧不进基线）。

#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "test_bitmap.hpp"
#include "nycdesk/media/frame_change.hpp"

namespace {

using nycdesk::media::ChangeConfig;
using nycdesk::media::FrameChangeDetector;
using nycdesk::test::TestBitmap;

}  // namespace

TEST(frame_change_first_frame_is_always_changed) {
  TestBitmap frame(320, 240, 128);
  FrameChangeDetector detector;
  CHECK(!detector.has_baseline());
  const auto first = detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  CHECK(first.changed);
  CHECK_EQ(first.dirty_blocks, 0u);
}

TEST(frame_change_identical_frames_become_static) {
  TestBitmap frame(320, 240, 128);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 3, 16});
  (void)detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  detector.Commit();
  for (std::uint32_t index = 0; index < 3; ++index) {
    const auto result = detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
    CHECK(!result.changed);
    CHECK_EQ(result.dirty_blocks, 0u);
    // 前两帧还不算「静止模式」：进静止要连续 enter_static_frames(3) 帧无变化。
    CHECK_EQ(detector.static_mode(), index + 1 >= 3u);
    detector.Commit();
  }
  CHECK_EQ(detector.static_streak(), 3u);
  CHECK(detector.static_mode());
}

// 这一条是整帧哈希判据的死因：真实桌面每帧都有 ±1..3 的抖动。
TEST(frame_change_pixel_noise_does_not_break_static) {
  TestBitmap frame(320, 240, 128);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 1, 16});
  (void)detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  detector.Commit();

  for (std::uint32_t round = 0; round < 5; ++round) {
    TestBitmap noisy = frame;
    for (std::size_t index = 0; index < noisy.pixels.size(); index += 4) {
      // 交替 ±2 的抖动：整帧没有一个字节与上一帧相同，但格子平均亮度几乎不变。
      const std::uint8_t delta = ((index / 4u + round) % 2u) == 0 ? 2u : static_cast<std::uint8_t>(-2);
      const std::uint8_t value = noisy.pixels[index];
      noisy.pixels[index + 0] = static_cast<std::uint8_t>(value + delta);
      noisy.pixels[index + 1] = static_cast<std::uint8_t>(value + delta);
      noisy.pixels[index + 2] = static_cast<std::uint8_t>(value + delta);
    }
    const auto result = detector.Analyze(noisy.data(), noisy.width, noisy.height, noisy.stride());
    CHECK(!result.changed);
    detector.Commit();
  }
  CHECK(detector.static_mode());
}

TEST(frame_change_real_edit_reports_aligned_roi) {
  TestBitmap frame(320, 240, 40);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 3, 16});
  (void)detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  detector.Commit();

  TestBitmap moved = frame;
  moved.FillRect(100, 80, 64, 48, 220);
  const auto result = detector.Analyze(moved.data(), moved.width, moved.height, moved.stride());
  CHECK(result.changed);
  CHECK(result.dirty_blocks >= 12u);  // 64x48 至少覆盖 4x3 个 16px 块
  CHECK(result.dirty_ratio > 0.0);
  // 脏区必须覆盖被改的矩形，并且落在 16px 宏块边界上。
  CHECK(result.roi_x <= 100u);
  CHECK(result.roi_y <= 80u);
  CHECK(result.roi_x + result.roi_width >= 164u);
  CHECK(result.roi_y + result.roi_height >= 128u);
  CHECK_EQ(result.roi_x % 16u, 0u);
  CHECK_EQ(result.roi_y % 16u, 0u);
  CHECK_EQ(result.roi_width % 16u, 0u);
}

// 单像素闪烁（光标尖、通知角标）不该换来一整帧。
TEST(frame_change_single_pixel_flash_is_ignored) {
  TestBitmap frame(320, 240, 128);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 3, 16});
  (void)detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  detector.Commit();

  TestBitmap flashed = frame;
  flashed.FillRect(160, 120, 2, 2, 255);
  const auto result = detector.Analyze(flashed.data(), flashed.width, flashed.height, flashed.stride());
  CHECK(!result.changed);
  CHECK_EQ(result.dirty_blocks, 1u);
}

TEST(frame_change_size_change_forces_frame) {
  TestBitmap small(320, 240, 128);
  FrameChangeDetector detector;
  (void)detector.Analyze(small.data(), small.width, small.height, small.stride());
  detector.Commit();
  CHECK(detector.has_baseline());

  TestBitmap wide(640, 240, 128);
  const auto result = detector.Analyze(wide.data(), wide.width, wide.height, wide.stride());
  CHECK(result.changed);
  CHECK(!detector.has_baseline());  // 尺寸变了：旧基线作废，等下一次 Commit
}

// 基线的语义：它代表「主控端屏幕上现在是什么」，也就是最后一次**发送**的帧。
TEST(frame_change_baseline_follows_commit_not_analysis) {
  TestBitmap first(320, 240, 40);
  TestBitmap second(320, 240, 200);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 3, 16});
  (void)detector.Analyze(first.data(), first.width, first.height, first.stride());
  detector.Commit();

  const auto changed_once = detector.Analyze(second.data(), second.width, second.height, second.stride());
  CHECK(changed_once.changed);
  // 没有 Commit（这一帧被跳过/没发出去）：下一帧与同一基线比，仍然是「有变化」。
  const auto changed_twice = detector.Analyze(second.data(), second.width, second.height, second.stride());
  CHECK(changed_twice.changed);

  detector.Commit();
  const auto settled = detector.Analyze(second.data(), second.width, second.height, second.stride());
  CHECK(!settled.changed);
}

TEST(frame_change_invalid_arguments_keep_baseline) {
  TestBitmap frame(320, 240, 128);
  FrameChangeDetector detector;
  (void)detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  detector.Commit();
  CHECK(detector.has_baseline());

  CHECK(!detector.Analyze(nullptr, frame.width, frame.height, frame.stride()).changed);
  CHECK(!detector.Analyze(frame.data(), 0, frame.height, frame.stride()).changed);
  CHECK(!detector.Analyze(frame.data(), frame.width, frame.height, 16).changed);  // stride 不足
  CHECK(detector.has_baseline());

  detector.Reset();
  CHECK(!detector.has_baseline());
  CHECK(detector.Analyze(frame.data(), frame.width, frame.height, frame.stride()).changed);
}
