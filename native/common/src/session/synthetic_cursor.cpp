// 合成光标源的实现。边界与用途见头文件。

#include "nycdesk/session/synthetic_cursor.hpp"

#include <algorithm>

namespace nycdesk {
namespace session {
namespace {

// 一张 16×16 的箭头位图（热点在 (0,0)），用字符串画出来只是为了在源码里看得见形状。
// 为什么不用系统里的真实箭头：那要把平台层的图标读取搬进 common（OS API 不允许），
// 而这份数据只服务验收 —— 客户端要验的是「按 shape_id 缓存位图 + 按热点对齐」这条路径，
// 与位图长得像不像箭头无关。
constexpr int kArrowEdge = 16;
constexpr const char* kArrowRows[kArrowEdge] = {
    "X...............",
    "XX..............",
    "XWX.............",
    "XWWX............",
    "XWWWX...........",
    "XWWWWX..........",
    "XWWWWWX.........",
    "XWWWWWWX........",
    "XWWWWWWWX.......",
    "XWWWWWWWWX......",
    "XWWWWWXXXXX.....",
    "XWWXWWX.........",
    "XWX.XWWX........",
    "XX..XWWX........",
    "X....XWWX.......",
    ".....XXX........",
};

}  // namespace

SyntheticCursorSource::SyntheticCursorSource() {
  shape_.width = kArrowEdge;
  shape_.height = kArrowEdge;
  shape_.hotspot_x = 0;
  shape_.hotspot_y = 0;
  shape_.color.assign(static_cast<std::size_t>(kArrowEdge) * kArrowEdge * 4u, 0);
  shape_.op.assign(static_cast<std::size_t>(kArrowEdge) * kArrowEdge, 0);
  for (int row = 0; row < kArrowEdge; ++row) {
    for (int column = 0; column < kArrowEdge; ++column) {
      const char cell = kArrowRows[row][column];
      const std::size_t index = static_cast<std::size_t>(row) * kArrowEdge + static_cast<std::size_t>(column);
      if (cell == '.') {
        continue;  // 全透明：客户端据此不画这一个像素
      }
      // X = 黑边，W = 白心：与系统箭头同一套观感（黑描边保证在任意背景上都看得见）。
      const std::uint8_t value = (cell == 'X') ? 0x00 : 0xFF;
      shape_.color[index * 4u + 0u] = value;
      shape_.color[index * 4u + 1u] = value;
      shape_.color[index * 4u + 2u] = value;
      shape_.color[index * 4u + 3u] = 0xFF;
      shape_.op[index] = static_cast<std::uint8_t>(media::CursorPixelOp::kOpaque);
    }
  }
}

void SyntheticCursorSource::SetDisplay(std::int32_t x, std::int32_t y, std::uint32_t width,
                                       std::uint32_t height) noexcept {
  x_ = x;
  y_ = y;
  width_ = width;
  height_ = height;
}

void SyntheticCursorSource::SetPositionNorm(std::uint32_t x_norm, std::uint32_t y_norm) noexcept {
  x_norm_ = std::min<std::uint32_t>(x_norm, 10000u);
  y_norm_ = std::min<std::uint32_t>(y_norm, 10000u);
}

bool SyntheticCursorSource::ReadCursor(media::CursorSample* out) {
  if (out == nullptr || width_ == 0 || height_ == 0) {
    // 不知道目标屏多大就算不出像素坐标：如实说"这一刻读不到"，不要编一个 (0,0)。
    return false;
  }
  *out = media::CursorSample{};
  // 归一 → 像素：与 session.input 的反向换算同一口径（0..10000 覆盖整块屏）。
  out->screen_x = x_ + static_cast<std::int32_t>(
                           (static_cast<std::int64_t>(x_norm_) * width_ + 5000) / 10000);
  out->screen_y = y_ + static_cast<std::int32_t>(
                           (static_cast<std::int64_t>(y_norm_) * height_ + 5000) / 10000);
  out->visible = visible_;
  out->shape = shape_;
  return true;
}

}  // namespace session
}  // namespace nycdesk
