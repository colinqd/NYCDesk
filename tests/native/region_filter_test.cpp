// 区域处理用例：强度为 0 必须一个字节都不动；开着的时候只该动被标记的块。

#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "test_bitmap.hpp"
#include "nycdesk/media/region_filter.hpp"
#include "nycdesk/media/text_mask.hpp"

namespace {

using nycdesk::media::ApplyRegionFilter;
using nycdesk::media::RegionFilterConfig;
using nycdesk::media::TextMask;
using nycdesk::media::TextProtectEvent;
using nycdesk::media::TextProtectGate;
using nycdesk::test::TestBitmap;

TextMask MaskAll(std::uint32_t width, std::uint32_t height, std::uint32_t cell, bool text) {
  TextMask mask;
  const std::uint32_t cols = (width + cell - 1) / cell;
  const std::uint32_t rows = (height + cell - 1) / cell;
  mask.SetGrid(cols, rows, cell, std::vector<std::uint8_t>(cols * rows, text ? 1 : 0));
  return mask;
}

}  // namespace

TEST(region_filter_zero_strength_is_bit_exact_noop) {
  TestBitmap frame(64, 48, 90);
  frame.Set(10, 10, 200);
  const std::vector<std::uint8_t> before = frame.pixels;
  TextMask mask = MaskAll(frame.width, frame.height, 8, true);
  const RegionFilterConfig config{};  // 全 0
  CHECK(!config.active());
  CHECK_EQ(ApplyRegionFilter(mask, config, frame.pixels.data(), frame.width, frame.height, frame.stride()),
           0u);
  CHECK(frame.pixels == before);
}

// 文字块锐化：一段软边（渐变过渡两像素）在锐化后对比度必须变大。
TEST(region_filter_sharpens_text_contrast) {
  TestBitmap frame(64, 48, 128);
  for (std::uint32_t y = 0; y < frame.height; ++y) {
    for (std::uint32_t x = 0; x < frame.width; ++x) {
      frame.Set(x, y, x < 32 ? 100 : (x < 34 ? 128 : 156));
    }
  }
  const int before_low = frame.Get(31, 20);
  const int before_high = frame.Get(34, 20);
  const int before_span = before_high - before_low;

  TextMask mask = MaskAll(frame.width, frame.height, 8, true);
  RegionFilterConfig config{};
  config.text_sharpen = 2;
  const std::uint64_t changed =
      ApplyRegionFilter(mask, config, frame.pixels.data(), frame.width, frame.height, frame.stride());
  CHECK(changed > 0u);
  const int after_span = static_cast<int>(frame.Get(34, 20)) - static_cast<int>(frame.Get(31, 20));
  CHECK(after_span > before_span);
}

// 平涂区的抖动（噪声）在平滑后峰峰值必须下降；文字块之外的像素不受平滑影响。
TEST(region_filter_smooth_reduces_flat_noise) {
  TestBitmap frame(64, 48, 120);
  for (std::uint32_t y = 0; y < frame.height; ++y) {
    for (std::uint32_t x = 0; x < frame.width; ++x) {
      const std::uint8_t noise = ((x * 7u + y * 13u) % 3u) == 0 ? 128 : 112;
      frame.Set(x, y, noise);
    }
  }
  TextMask mask = MaskAll(frame.width, frame.height, 8, false);
  RegionFilterConfig config{};
  config.background_smooth = 1;
  const std::uint64_t changed =
      ApplyRegionFilter(mask, config, frame.pixels.data(), frame.width, frame.height, frame.stride());
  CHECK_EQ(changed, static_cast<std::uint64_t>(frame.width) * frame.height);

  int min_value = 255;
  int max_value = 0;
  for (std::uint32_t y = 2; y + 2 < frame.height; ++y) {
    for (std::uint32_t x = 2; x + 2 < frame.width; ++x) {
      const int value = frame.Get(x, y);
      min_value = value < min_value ? value : min_value;
      max_value = value > max_value ? value : max_value;
    }
  }
  CHECK(max_value - min_value <= 4);  // 原图峰峰值 16，平滑后应显著收窄
}

// 掩码与帧不是同一套网格时：不修改任何字节（拿错位掩码锐化会把画面切成一格一格）。
TEST(region_filter_mismatched_mask_is_noop) {
  TestBitmap frame(64, 48, 100);
  for (std::uint32_t x = 0; x < frame.width; ++x) {
    frame.Set(x, 10, static_cast<std::uint8_t>(x % 2 ? 90 : 110));
  }
  const std::vector<std::uint8_t> before = frame.pixels;
  TextMask mask = MaskAll(32, 24, 8, true);  // 网格比帧小一半
  RegionFilterConfig config{};
  config.text_sharpen = 2;
  CHECK_EQ(ApplyRegionFilter(mask, config, frame.pixels.data(), frame.width, frame.height, frame.stride()),
           0u);
  CHECK(frame.pixels == before);
}

TEST(region_filter_partial_mask_only_touches_text_cells) {
  TestBitmap frame(64, 48, 100);
  for (std::uint32_t y = 0; y < frame.height; ++y) {
    for (std::uint32_t x = 0; x < frame.width; ++x) {
      frame.Set(x, y, static_cast<std::uint8_t>((x / 2) % 2 ? 80 : 160));
    }
  }
  const std::vector<std::uint8_t> before = frame.pixels;

  TextMask mask;
  std::vector<std::uint8_t> cells(8 * 6, 0);  // 64/8 x 48/8
  cells[0 * 8 + 0] = 1;                       // 只有左上角那一块标成文字
  mask.SetGrid(8, 6, 8, cells);
  RegionFilterConfig config{};
  config.text_sharpen = 2;
  const std::uint64_t changed =
      ApplyRegionFilter(mask, config, frame.pixels.data(), frame.width, frame.height, frame.stride());
  CHECK_EQ(changed, 64u);  // 8x8 一块

  // 文字块之外逐字节不变（含 alpha）。
  for (std::uint32_t y = 0; y < frame.height; ++y) {
    for (std::uint32_t x = 0; x < frame.width; ++x) {
      const bool inside = x < 8 && y < 8;
      const std::size_t index = (static_cast<std::size_t>(y) * frame.width + x) * 4u;
      if (inside) {
        continue;
      }
      CHECK_EQ(frame.pixels[index], before[index]);
      CHECK_EQ(frame.pixels[index + 3], before[index + 3]);
    }
  }
}

// ---- 文字保护开关（双阈值滞回）----
//
// 判据要能挡住「码率在阈值上下抖」这件事：单阈值实现下 799↔801 的抖动会让开关逐拍切换，
// 主控端看到的是字一会儿清楚一会儿糊。这里钉住的是**中间带保持**与**只在迁移时报告**。

TEST(text_protect_gate_holds_state_inside_band) {
  TextProtectGate gate(800, 1200);
  TextProtectEvent event = TextProtectEvent::None;

  CHECK(!gate.Update(1500, &event));  // 高码率：关
  CHECK(event == TextProtectEvent::None);

  CHECK(gate.Update(600, &event));  // 低于 enter：开
  CHECK(event == TextProtectEvent::On);

  CHECK(gate.Update(1000, &event));  // 中间带：保持开，并报一次「是滞回挡住的」
  CHECK(event == TextProtectEvent::HoldOn);

  CHECK(gate.Update(900, &event));  // 中间带内继续抖动：不再刷日志
  CHECK(event == TextProtectEvent::None);

  CHECK(!gate.Update(1300, &event));  // 高于 exit：关
  CHECK(event == TextProtectEvent::Off);

  CHECK(!gate.Update(1100, &event));  // 中间带：保持关
  CHECK(event == TextProtectEvent::HoldOff);

  CHECK(!gate.Update(1000, &event));  // 带内继续抖动：不再刷日志
  CHECK(event == TextProtectEvent::None);

  CHECK(gate.Update(800, &event));  // 等于 enter 也算「低」：开
  CHECK(event == TextProtectEvent::On);
}

// 抖动 ±1 跨越单阈值时，滞回只允许发生一次真实迁移。
TEST(text_protect_gate_does_not_flap_on_jitter) {
  TextProtectGate gate(800, 1200);
  TextProtectEvent event = TextProtectEvent::None;
  (void)gate.Update(900, &event);  // 起点：关（中间带）
  int ons = 0;
  int offs = 0;
  for (int index = 0; index < 20; ++index) {
    const std::uint32_t kbps = (index % 2 == 0) ? 799u : 801u;
    const bool on = gate.Update(kbps, &event);
    if (event == TextProtectEvent::On) {
      ++ons;
      CHECK(on);
    }
    if (event == TextProtectEvent::Off) {
      ++offs;
    }
  }
  CHECK_EQ(ons, 1);  // 800 以下开一次
  CHECK_EQ(offs, 0); // 没有回到 1200 以上，不许关
}

TEST(text_protect_gate_swaps_inverted_thresholds) {
  const TextProtectGate gate(1200, 800);
  CHECK_EQ(gate.enter_kbps(), 800u);
  CHECK_EQ(gate.exit_kbps(), 1200u);
}
