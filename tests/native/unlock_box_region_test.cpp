// 口令框像素判据（NYCD-352 F-10）：helper_win.cpp 的 BoxRegionChanged 抽成纯逻辑后钉住。
//
// 判据的意义：DirectUI 自绘的口令框对某条注入通道可能完全不响应，而「没响应」与
// 「响应了但口令错」在日志里长得一样。只比口令框那一块，变化像素 ≥150 才算字符进去了。
// 反向验证：把阈值改成 1（光标闪烁也判进去）或去掉框裁剪（框外变化也算），下面用例变红。

#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/unlock/box_region.hpp"

namespace {

using nycdesk::unlock::BoxRegionChanged;
using nycdesk::unlock::PixelBox;

constexpr std::uint32_t kWidth = 64;
constexpr std::uint32_t kHeight = 32;

std::vector<std::uint32_t> Frame() {
  return std::vector<std::uint32_t>(kWidth * kHeight, 0xFF101010u);
}

// 在框内按行优先涂白 count 个像素（不越出框）。
void PaintBox(std::vector<std::uint32_t>* frame, const PixelBox& box, int count) {
  int painted = 0;
  for (int y = box.top; y < box.bottom && painted < count; ++y) {
    for (int x = box.left; x < box.right && painted < count; ++x) {
      (*frame)[static_cast<std::size_t>(y) * kWidth + static_cast<std::size_t>(x)] = 0xFFFFFFFFu;
      ++painted;
    }
  }
}

}  // namespace

TEST(unlock_box_region_threshold_is_150_pixels) {
  const std::vector<std::uint32_t> before = Frame();
  const PixelBox box{8, 4, 40, 20};  // 32x16 = 512 像素
  int changed = -1;
  // 光标闪烁（32 像素）不算字符进去。
  std::vector<std::uint32_t> after = before;
  PaintBox(&after, box, 32);
  CHECK(!BoxRegionChanged(before, after, box, kWidth, kHeight, &changed));
  CHECK_EQ(changed, 32);
  // 149 像素仍不算；150 像素才算 —— 阈值边界两侧各钉一次。
  after = before;
  PaintBox(&after, box, 149);
  CHECK(!BoxRegionChanged(before, after, box, kWidth, kHeight, &changed));
  CHECK_EQ(changed, 149);
  after = before;
  PaintBox(&after, box, 150);
  CHECK(BoxRegionChanged(before, after, box, kWidth, kHeight, &changed));
  CHECK_EQ(changed, 150);
}

TEST(unlock_box_region_ignores_outside_and_clips_to_frame) {
  const std::vector<std::uint32_t> before = Frame();
  const PixelBox box{8, 4, 40, 20};
  // 框外整片改掉：不许算进 changed。
  std::vector<std::uint32_t> outside = before;
  for (std::uint32_t y = 0; y < kHeight; ++y) {
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      if (x < 8 || x >= 40 || y < 4 || y >= 20) {
        outside[static_cast<std::size_t>(y) * kWidth + x] = 0xFFFFFFFFu;
      }
    }
  }
  int changed = -1;
  CHECK(!BoxRegionChanged(before, outside, box, kWidth, kHeight, &changed));
  CHECK_EQ(changed, 0);

  // 框越界（负坐标 / 超出宽高）：按画面边界裁剪，不越界读。
  const PixelBox clipped{-4, -4, 12, 8};  // 实际 12x8 = 96 像素
  std::vector<std::uint32_t> inside = before;
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 12; ++x) {
      inside[static_cast<std::size_t>(y) * kWidth + static_cast<std::size_t>(x)] = 0xFFFFFFFFu;
    }
  }
  CHECK(!BoxRegionChanged(before, inside, clipped, kWidth, kHeight, &changed));
  CHECK_EQ(changed, 96);
  // 框完全在画面外 / 空框 / 尺寸不一致 / 零尺寸：一律 false 且 changed=0。
  CHECK(!BoxRegionChanged(before, inside, PixelBox{100, 100, 120, 120}, kWidth, kHeight, &changed));
  CHECK_EQ(changed, 0);
  CHECK(!BoxRegionChanged(before, inside, PixelBox{10, 10, 10, 20}, kWidth, kHeight, &changed));
  CHECK(!BoxRegionChanged(before, std::vector<std::uint32_t>(before.size() - 1, 0), box, kWidth,
                          kHeight, &changed));
  CHECK_EQ(changed, 0);
  CHECK(!BoxRegionChanged(before, inside, box, 0, 0, &changed));
}
