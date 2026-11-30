// 单测共用的合成帧构造器（BGRA8，白色不透明 alpha）。
//
// 为什么放公共头而不是每个用例各写一份：三份一模一样的 Bitmap 会直接撞 dup 门禁
// （2026-11-30 实测：三处各 ~200 token 的构造器把余量从 +324 打到 −532）。
// 共用一份之后，「造一张 320x240 的灰底图」这条语义也只有一种写法。

#ifndef NYCDESK_TESTS_TEST_BITMAP_HPP_
#define NYCDESK_TESTS_TEST_BITMAP_HPP_

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nycdesk {
namespace test {

struct TestBitmap {
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::vector<std::uint8_t> pixels;

  TestBitmap(std::uint32_t w, std::uint32_t h, std::uint8_t luma)
      : width(w), height(h), pixels(static_cast<std::size_t>(w) * h * 4u) {
    for (std::uint32_t y = 0; y < h; ++y) {
      for (std::uint32_t x = 0; x < w; ++x) {
        Set(x, y, luma);
      }
    }
  }

  void Set(std::uint32_t x, std::uint32_t y, std::uint8_t luma) {
    std::uint8_t* p = pixels.data() + (static_cast<std::size_t>(y) * width + x) * 4u;
    p[0] = luma;
    p[1] = luma;
    p[2] = luma;
    p[3] = 255;
  }

  std::uint8_t Get(std::uint32_t x, std::uint32_t y) const {
    return pixels[(static_cast<std::size_t>(y) * width + x) * 4u];
  }

  void FillRect(std::uint32_t x0, std::uint32_t y0, std::uint32_t w, std::uint32_t h,
                std::uint8_t luma) {
    for (std::uint32_t y = y0; y < y0 + h && y < height; ++y) {
      for (std::uint32_t x = x0; x < x0 + w && x < width; ++x) {
        Set(x, y, luma);
      }
    }
  }

  const std::uint8_t* data() const { return pixels.data(); }
  std::uint32_t stride() const { return width * 4u; }
};

// 模拟一整段「文字」：3px 高的深色横条 + 5px 空隙，横条内每 6 列画 4 列。
// 不追求真实字形，只要求梯度与对比度与真实文字同量级（文字检测的判据就是这两项）。
inline void PaintTextStripes(TestBitmap* frame, std::uint32_t x0, std::uint32_t y0, std::uint32_t w,
                             std::uint32_t h) {
  for (std::uint32_t y = y0; y < y0 + h; ++y) {
    if (((y - y0) % 8u) >= 3u) {
      continue;
    }
    for (std::uint32_t x = x0; x < x0 + w; ++x) {
      if (((x - x0) % 6u) < 4u) {
        frame->Set(x, y, 24);
      }
    }
  }
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_TEST_BITMAP_HPP_
