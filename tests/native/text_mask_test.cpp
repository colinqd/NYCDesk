// 文字区域检测用例：算法只认「块级梯度 + 亮度对比 + 连通域」，这里把四条边界钉住 ——
// 字要检出来、平涂/渐变不能误报、孤立块要剔掉、非法输入要有确定的空结果。

#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "test_bitmap.hpp"
#include "nycdesk/media/text_mask.hpp"

namespace {

using nycdesk::media::DetectText;
using nycdesk::media::TextMask;
using nycdesk::media::TextMaskConfig;
using nycdesk::test::PaintTextStripes;
using nycdesk::test::TestBitmap;

}  // namespace

TEST(text_mask_detects_glyph_stripes) {
  TestBitmap frame(320, 240, 236);
  PaintTextStripes(&frame, 40, 40, 240, 96);
  TextMask mask;
  DetectText(frame.data(), frame.width, frame.height, frame.stride(), TextMaskConfig{}, &mask);

  CHECK_EQ(mask.cols(), 40u);
  CHECK_EQ(mask.rows(), 30u);
  CHECK(mask.coverage() > 0.05);
  CHECK(mask.coverage() < 0.6);  // 只有那一带是字，不该整屏都是
  CHECK(!mask.regions().empty());

  // 文字带中心必须有文字块；右下角空白区不能有。
  CHECK(mask.cell_is_text(20, 10));  // 像素 (160, 80)
  CHECK(!mask.cell_is_text(35, 25));
  const auto& region = mask.regions().front();
  CHECK(region.width > 0u);
  CHECK(region.height > 0u);
}

TEST(text_mask_ignores_flat_and_gentle_gradient) {
  TestBitmap flat(320, 240, 128);
  TextMask flat_mask;
  DetectText(flat.data(), flat.width, flat.height, flat.stride(), TextMaskConfig{}, &flat_mask);
  CHECK_EQ(flat_mask.coverage(), 0.0);

  // 每列 +1 的缓变（0..319 → 128..447 会被截断，所以用 +1/8）：这是桌面渐变壁纸的典型样子。
  TestBitmap gradient(320, 240, 128);
  for (std::uint32_t y = 0; y < gradient.height; ++y) {
    for (std::uint32_t x = 0; x < gradient.width; ++x) {
      gradient.Set(x, y, static_cast<std::uint8_t>(64 + x / 8));
    }
  }
  TextMask gradient_mask;
  DetectText(gradient.data(), gradient.width, gradient.height, gradient.stride(), TextMaskConfig{},
             &gradient_mask);
  CHECK_EQ(gradient_mask.coverage(), 0.0);
}

TEST(text_mask_rejects_isolated_block) {
  TestBitmap frame(320, 240, 236);
  // 一个 8x8 的黑块 = 恰好一个梯度块，连通域只有 1 块 < min_component_cells(3)。
  for (std::uint32_t y = 16; y < 24; ++y) {
    for (std::uint32_t x = 16; x < 24; ++x) {
      frame.Set(x, y, 0);
    }
  }
  TextMask mask;
  DetectText(frame.data(), frame.width, frame.height, frame.stride(), TextMaskConfig{}, &mask);
  CHECK_EQ(mask.coverage(), 0.0);
  CHECK(mask.regions().empty());
}

TEST(text_mask_invalid_input_clears_mask) {
  TestBitmap frame(64, 64, 200);
  TextMask mask;
  DetectText(frame.data(), frame.width, frame.height, frame.stride(), TextMaskConfig{}, &mask);
  CHECK(mask.cols() > 0u);

  DetectText(nullptr, frame.width, frame.height, frame.stride(), TextMaskConfig{}, &mask);
  CHECK_EQ(mask.cols(), 0u);
  CHECK_EQ(mask.coverage(), 0.0);
  DetectText(frame.data(), frame.width, frame.height, 8, TextMaskConfig{}, &mask);  // stride 不足
  CHECK_EQ(mask.rows(), 0u);
}

TEST(text_mask_manual_grid_lookup) {
  TextMask mask;
  std::vector<std::uint8_t> cells = {0, 1, 0, 0};
  mask.SetGrid(2, 2, 8, cells);
  CHECK_EQ(mask.cols(), 2u);
  CHECK(mask.cell_is_text(1, 0));
  CHECK(!mask.cell_is_text(0, 0));
  CHECK(!mask.cell_is_text(2, 0));  // 越界一律 false，不崩
  CHECK_EQ(mask.coverage(), 0.25);
}

// 照片/高频纹理不能被当成文字去锐化（2026-11-30 的副作用实测：8 Mbps 下照片页 SSIM
// 0.9646 → 0.8695、平坦区噪声放大约 4.8 倍）。判据是「块内主导亮度占比」：
// 文字块是双峰（大片背景 + 一笔墨），纹理块是单峰弥散。
TEST(text_mask_rejects_photo_texture) {
  // 平滑渐变 + ±32 的细颗粒（照片/壁纸的典型样子）：块内亮度弥散，没有主导值。
  // 判据必须把它挡在门外 —— 否则低码率下锐化会把噪点放大 4~5 倍（8 Mbps 实测 SSIM
  // 0.9646 → 0.8695）。代价写清楚：**文字画在照片背景上时不享受锐化**，这是刻意的取舍
  // （照片上放大噪声比字略糊更糟），平涂 UI 上的小字才是这条路径的靶子。
  TestBitmap photo(320, 240, 128);
  std::uint32_t seed = 12345;
  for (std::uint32_t y = 0; y < photo.height; ++y) {
    for (std::uint32_t x = 0; x < photo.width; ++x) {
      seed = seed * 1103515245u + 12345u;
      const int grain = static_cast<int>((seed >> 16u) & 0x3Fu) - 32;
      int base = 90 + static_cast<int>(x / 8u);
      const int value = base + grain;
      photo.Set(x, y, static_cast<std::uint8_t>(value < 0 ? 0 : (value > 255 ? 255 : value)));
    }
  }
  TextMask mask;
  DetectText(photo.data(), photo.width, photo.height, photo.stride(), TextMaskConfig{}, &mask);
  CHECK(mask.coverage() < 0.02);

  // 反证：同一套判据在平涂底 + 文字上必须照样工作（否则「什么都不检」也能让上面变绿）。
  TestBitmap page(320, 240, 236);
  PaintTextStripes(&page, 40, 40, 200, 96);
  TextMask with_text;
  DetectText(page.data(), page.width, page.height, page.stride(), TextMaskConfig{}, &with_text);
  CHECK(with_text.coverage() > 0.01);
  CHECK(with_text.coverage() < 0.4);
}

// 覆盖率双阈值滞回：进入用高阈值、退出用低阈值，中间保持。
TEST(text_coverage_gate_enters_high_exits_low) {
  nycdesk::media::TextCoverageGate gate(0.04, 0.015);
  CHECK(!gate.Update(0.01));   // 几乎没有字：不保护
  CHECK(gate.Update(0.045));   // 越过进入阈值：开
  CHECK(gate.Update(0.020));   // 落进中间带：保持开（单阈值会在这里误关）
  CHECK(!gate.Update(0.014));  // 低于退出阈值：关
  CHECK(!gate.Update(0.030));  // 中间带：保持关
  CHECK(gate.Update(0.040));   // 等于进入阈值：开
}

// 覆盖率在阈值上下抖：只允许一次真实迁移。
TEST(text_coverage_gate_does_not_flap_on_jitter) {
  nycdesk::media::TextCoverageGate gate(0.04, 0.015);
  int transitions = 0;
  bool previous = gate.active();
  for (int index = 0; index < 20; ++index) {
    const double coverage = (index % 2 == 0) ? 0.039 : 0.041;
    const bool on = gate.Update(coverage);
    if (on != previous) {
      ++transitions;
      previous = on;
    }
  }
  CHECK_EQ(transitions, 1);
  CHECK(gate.active());
}

TEST(text_coverage_gate_swaps_inverted_thresholds) {
  const nycdesk::media::TextCoverageGate gate(0.01, 0.05);
  CHECK(gate.enter_ratio() > gate.exit_ratio());
}
