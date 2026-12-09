// 帧变化检测（静止判定）用例。
//
// 这里钉住的都是**产品级判据**，不是实现细节：
//   ① 逐像素噪声不能让静止检测失效（整帧哈希那一版正是死在这里）；
//   ② 单像素闪烁不该换来一整帧（脏块阈值）；
//   ③ 真实内容变化必须立刻恢复出帧，并给出宏块对齐的脏区包围盒；
//   ④ 基线跟着**发送**走，不跟着采集走（跳过的帧不进基线）；
//   ⑤ 格级平均亮度的盲区（小字换色、细线移动）必须被采样点复核捞回来 ——
//      这两条要**同时**断言「格级没判脏」和「复核判脏」，否则换回旧实现也照样绿。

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
  CHECK_EQ(first.dirty_block_count, 0u);
}

TEST(frame_change_identical_frames_become_static) {
  TestBitmap frame(320, 240, 128);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 3, 16});
  (void)detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  detector.Commit();
  for (std::uint32_t index = 0; index < 3; ++index) {
    const auto result = detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
    CHECK(!result.changed);
    CHECK_EQ(result.dirty_block_count, 0u);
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

TEST(frame_change_real_edit_reports_aligned_dirty_bbox) {
  TestBitmap frame(320, 240, 40);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 3, 16});
  (void)detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  detector.Commit();

  TestBitmap moved = frame;
  moved.FillRect(100, 80, 64, 48, 220);
  const auto result = detector.Analyze(moved.data(), moved.width, moved.height, moved.stride());
  CHECK(result.changed);
  CHECK(result.dirty_block_count >= 12u);  // 64x48 至少覆盖 4x3 个 16px 块
  CHECK(result.dirty_area_ratio > 0.0);
  CHECK_EQ(result.dirty_regions_count, 1u);  // 一块连着的脏区 = 一处地方在动
  CHECK(result.dirty_motion_score > 0.0);
  // 包围盒必须覆盖被改的矩形，并且落在 16px 宏块边界上。
  CHECK(result.dirty_bbox_x <= 100u);
  CHECK(result.dirty_bbox_y <= 80u);
  CHECK(result.dirty_bbox_x + result.dirty_bbox_width >= 164u);
  CHECK(result.dirty_bbox_y + result.dirty_bbox_height >= 128u);
  CHECK_EQ(result.dirty_bbox_x % 16u, 0u);
  CHECK_EQ(result.dirty_bbox_y % 16u, 0u);
  CHECK_EQ(result.dirty_bbox_width % 16u, 0u);
  CHECK(!result.dirty_bbox_full_frame);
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
  // 一级判据没到阈值（格子平均被 2x2 摊薄），二级复核最多点亮 1 个块 —— 仍不到 edge_min_blocks(2)。
  CHECK(result.dirty_block_count + result.edge_block_count <= 1u);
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

// 格级平均亮度的盲区之一：小字**换色**但亮度几乎不变。
//
// 真实场景是状态栏由蓝变暗红、日志里的高亮从青换成品红。一行小字只占一格的一成像素，
// 整格平均亮度差 0.3，远低于 cell_threshold=6 —— 旧实现会判「静止」，主控端停在旧颜色的画面上。
TEST(frame_change_small_text_recolor_is_detected) {
  const std::uint8_t kBlue[3] = {200, 0, 0};    // B,G,R：亮度 ≈ 23
  const std::uint8_t kDarkRed[3] = {0, 20, 40}; // 亮度 ≈ 24：换色但不换亮度
  TestBitmap frame(320, 240, 128);
  const auto paint = [&frame](const std::uint8_t* color) {
    for (std::uint32_t y = 32; y < 112; ++y) {
      if (((y - 32) % 8u) >= 3u) {
        continue;
      }
      for (std::uint32_t x = 32; x < 160; ++x) {
        if (((x - 32) % 6u) >= 4u) {
          continue;
        }
        std::uint8_t* pixel =
            frame.pixels.data() + (static_cast<std::size_t>(y) * frame.width + x) * 4u;
        pixel[0] = color[0];
        pixel[1] = color[1];
        pixel[2] = color[2];
      }
    }
  };

  paint(kBlue);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 3, 16, 24, 2, 3, 3.0});
  (void)detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  detector.Commit();

  paint(kDarkRed);
  const auto result = detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  CHECK(result.changed);
  CHECK(result.edge_checked);
  // 关键：dirty_block_count 是复核后的总数、edge_block_count 只记复核新发现的块，
  // 两者相等就说明**格级一个脏块都没看见** —— 这条用例只有采样点复核能救回来。
  CHECK(result.edge_block_count >= 2u);
  CHECK_EQ(result.edge_block_count, result.dirty_block_count);
  CHECK(result.dirty_area_ratio > 0.0);  // 几何按复核后的脏块算
}

// 盲区之二：一像素细线**移位**。格子平均只差 4.5（低于阈值 6），但主控端看到的是「线挪了一格」。
TEST(frame_change_thin_line_shift_is_detected) {
  TestBitmap frame(320, 240, 128);
  frame.FillRect(41, 0, 1, 240, 200);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 3, 16, 24, 2, 3, 3.0});
  (void)detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  detector.Commit();

  TestBitmap moved = frame;
  moved.FillRect(41, 0, 1, 240, 128);
  moved.FillRect(38, 0, 1, 240, 200);
  const auto result = detector.Analyze(moved.data(), moved.width, moved.height, moved.stride());
  CHECK(result.changed);
  CHECK(result.edge_checked);
  CHECK(result.edge_block_count >= 2u);
  CHECK_EQ(result.edge_block_count, result.dirty_block_count);
  CHECK(result.dirty_bbox_x <= 38u);
  CHECK(result.dirty_bbox_x + result.dirty_bbox_width >= 42u);
}

// 两处分开的脏区 = 两个连通域，包围盒把它们一起框住（这时包围盒类指标要能自证失真）。
TEST(frame_change_reports_region_count_and_bbox_gain) {
  TestBitmap frame(320, 240, 40);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 3, 16, 24, 2, 3, 3.0});
  (void)detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  detector.Commit();

  TestBitmap edited = frame;
  edited.FillRect(16, 16, 32, 32, 240);
  edited.FillRect(240, 180, 32, 32, 240);
  const auto result = detector.Analyze(edited.data(), edited.width, edited.height, edited.stride());
  CHECK(result.changed);
  CHECK_EQ(result.dirty_regions_count, 2u);
  CHECK(result.dirty_area_ratio > 0.0);
  // 包围盒面积远大于脏块面积：这正是「包围盒当局部区域用」会失真的场景。
  CHECK(result.dirty_bbox_area_ratio > result.dirty_area_ratio * 3.0);
  CHECK(!result.dirty_bbox_full_frame);  // 两处还不够「分散」，包围盒仍然有意义
}

// 脏块分散到三处以上：包围盒会盖住大半屏，此时按整帧报，让调用方走全画面路径。
TEST(frame_change_scattered_dirty_reports_full_frame) {
  TestBitmap frame(320, 240, 40);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 3, 16, 24, 2, 3, 3.0});
  (void)detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  detector.Commit();

  TestBitmap edited = frame;
  edited.FillRect(0, 0, 32, 32, 240);
  edited.FillRect(272, 0, 32, 32, 240);
  edited.FillRect(0, 200, 32, 32, 240);
  const auto result = detector.Analyze(edited.data(), edited.width, edited.height, edited.stride());
  CHECK(result.changed);
  CHECK_EQ(result.dirty_regions_count, 3u);
  CHECK(result.dirty_bbox_full_frame);
  CHECK_EQ(result.dirty_bbox_width, 320u);
  CHECK_EQ(result.dirty_bbox_height, 240u);
  CHECK(result.dirty_bbox_area_ratio > 0.99);
}

// 指标口径：脏块面积比 ≈ 被改矩形的面积比，变化幅度以亮度差为量纲。
TEST(frame_change_metrics_match_edited_area) {
  TestBitmap frame(320, 240, 40);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 3, 16, 24, 2, 3, 3.0});
  (void)detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
  detector.Commit();

  TestBitmap edited = frame;
  edited.FillRect(64, 64, 64, 48, 220);  // 4x3 个 16px 块 = 3072 像素 / 76800 ≈ 0.04
  const auto result = detector.Analyze(edited.data(), edited.width, edited.height, edited.stride());
  CHECK(result.changed);
  CHECK_EQ(result.dirty_block_count, 12u);
  CHECK(result.dirty_area_ratio > 0.039 && result.dirty_area_ratio < 0.041);
  CHECK(result.dirty_motion_score > 0.6 && result.dirty_motion_score < 0.8);  // (220-40)/255
}

// 任务栏时钟走一秒不能算静止：用户看到的是「屏幕卡死」，实际只是画面里 40x16 的一块在变。
// 这里跑 60 帧：两次跳秒，其余帧完全不动 —— 断言「跳秒那两帧判在变、其余帧判静止」。
// （更刁钻的「小字换色 / 细线移位」由上面两条用例钉住，它们格级一个脏块都没有。）
TEST(frame_change_taskbar_clock_tick_is_not_static) {
  TestBitmap base(320, 240, 40);
  base.FillRect(0, 216, 320, 24, 60);           // 任务栏
  const auto paint_clock = [](TestBitmap* frame, int tick) {
    frame->FillRect(272, 220, 40, 16, 60);      // 先擦掉上一秒
    for (int index = 0; index < 4; ++index) {
      frame->FillRect(static_cast<std::uint32_t>(274 + index * 9 + tick * 2), 222, 3, 12, 240);
    }
  };

  paint_clock(&base, 0);
  FrameChangeDetector detector(ChangeConfig{16, 6, 2, 3, 16, 24, 2, 3, 3.0});
  (void)detector.Analyze(base.data(), base.width, base.height, base.stride());
  detector.Commit();

  int changed_frames = 0;
  for (int frame_index = 0; frame_index < 60; ++frame_index) {
    const int tick = (frame_index >= 20) ? (frame_index >= 40 ? 2 : 1) : 0;
    TestBitmap frame = base;
    paint_clock(&frame, tick);
    const auto result = detector.Analyze(frame.data(), frame.width, frame.height, frame.stride());
    if (result.changed) {
      ++changed_frames;
      CHECK(frame_index == 20 || frame_index == 40);  // 只有跳秒那两帧
      CHECK(result.dirty_regions_count >= 1u);
      detector.Commit();
    }
  }
  CHECK_EQ(changed_frames, 2);
}

// 指针动过就必须出一帧（2026-12-09 NYCD-200）。
//
// 现场：点击能落地（按钮走输入通道），指针却不跟随 —— 因为被控端把光标烘焙进画面，
// 而「只移动光标、背景没变」的帧可能落在静止判定的阈值以下（细描边被格子均值摊平、
// 25 个采样点没踩中）。判据不用像素、只用事实：上次发帧之后指针被移动过就发。
TEST(frame_change_pointer_move_forces_frame) {
  using nycdesk::media::PointerNeedsFrame;
  const std::uint64_t tx = 1000;
  // 没烘焙光标的后端：指针不在帧里，这条永远为假（Linux / 桌面壳自己叠本地光标）。
  CHECK(!PointerNeedsFrame(false, 2000, tx));
  // 从未下发过移动：没有事实可说，不逼帧。
  CHECK(!PointerNeedsFrame(true, 0, tx));
  // 移动发生在上次发帧**之后** → 必须发。
  CHECK(PointerNeedsFrame(true, 2000, tx));
  // 移动发生在之后但上次发帧更晚 → 这一帧已经把它带出去了。
  CHECK(!PointerNeedsFrame(true, 1000, tx));
  // 边界：同一微秒（移动与发帧同拍）算「已经带出去了」。
  CHECK(!PointerNeedsFrame(true, tx, tx));
}
