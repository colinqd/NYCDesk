// 光标烘焙：把光标形状合进一帧 BGRA8 画面。
//
// 这里的三条取舍（每条都对应一个肉眼可见的错误）：
//   1. **按 stride 走行，不按 width*4**：GDI 的 DIB 与 GPU 读回缓冲都可能带行尾 padding。
//      按 width*4 走，窄屏正常、带 padding 的路径整片斜切（与 FillFrameFromLayout 那次同源）。
//   2. **热点偏移在裁剪之前算**：帧内位置 = 光标屏幕坐标 - 屏原点 - 热点。
//      先裁剪再减热点，指针会整体偏离真实落点 —— 用户按下的位置和看到的箭头不在一处。
//   3. **alpha 用直式非预乘公式并四舍五入**：光标位图给的 alpha 是直式的；
//      截断而不是四舍五入会让半透明边缘比系统画的暗一档，抗锯齿描边变成灰边。

#include "nycdesk/media/cursor_bake.hpp"

#include <algorithm>

namespace nycdesk {
namespace media {
namespace {

// 直式 alpha 的 over 合成（目标恒为不透明：帧的 alpha 由后端给，DIB 一进来就是 0xFF）。
// +127 是四舍五入：/255 向下取整会让每一层半透明都暗一档。
std::uint8_t BlendOver(std::uint8_t source, std::uint8_t destination, std::uint8_t alpha) noexcept {
  const std::uint32_t value = static_cast<std::uint32_t>(source) * alpha +
                              static_cast<std::uint32_t>(destination) * (255u - alpha) + 127u;
  return static_cast<std::uint8_t>(value / 255u);
}

}  // namespace

bool CompositeCursor(const CursorShape& shape, std::int32_t cursor_x, std::int32_t cursor_y,
                     std::int32_t display_origin_x, std::int32_t display_origin_y, std::uint8_t* frame,
                     std::int32_t frame_width, std::int32_t frame_height,
                     std::uint32_t frame_stride) noexcept {
  if (frame == nullptr || frame_width <= 0 || frame_height <= 0 || !shape.valid()) {
    return false;
  }
  // 一行有效像素 = width*4；stride 小于它说明调用方把两个口径搞混了，按 stride 写会踩到下一行。
  if (frame_stride < static_cast<std::uint32_t>(frame_width) * 4u) {
    return false;
  }

  // 位图左上角在帧内的位置：热点对准光标屏幕坐标，再整体减去这块屏的虚拟桌面原点。
  const std::int32_t left = cursor_x - display_origin_x - shape.hotspot_x;
  const std::int32_t top = cursor_y - display_origin_y - shape.hotspot_y;

  // 与帧完全不相交：一个字节都不写，并如实回 false（上层据此知道这一帧没有指针）。
  if (left >= frame_width || top >= frame_height || left + shape.width <= 0 || top + shape.height <= 0) {
    return false;
  }

  // 裁剪到帧内：压到屏幕边缘的光标只画还在帧内的那部分。
  const std::int32_t first_x = std::max<std::int32_t>(0, left);
  const std::int32_t first_y = std::max<std::int32_t>(0, top);
  const std::int32_t last_x = std::min<std::int32_t>(frame_width, left + shape.width);
  const std::int32_t last_y = std::min<std::int32_t>(frame_height, top + shape.height);

  for (std::int32_t y = first_y; y < last_y; ++y) {
    const std::size_t shape_row = static_cast<std::size_t>(y - top);
    std::uint8_t* frame_row =
        frame + static_cast<std::size_t>(y) * frame_stride + static_cast<std::size_t>(first_x) * 4u;
    for (std::int32_t x = first_x; x < last_x; ++x, frame_row += 4u) {
      const std::size_t index = shape_row * static_cast<std::size_t>(shape.width) +
                                static_cast<std::size_t>(x - left);
      const std::uint8_t* source = shape.color.data() + index * 4u;
      switch (static_cast<CursorPixelOp>(shape.op[index])) {
        case CursorPixelOp::kSkip:
          break;
        case CursorPixelOp::kOpaque:
          frame_row[0] = source[0];
          frame_row[1] = source[1];
          frame_row[2] = source[2];
          break;
        case CursorPixelOp::kBlend:
          frame_row[0] = BlendOver(source[0], frame_row[0], source[3]);
          frame_row[1] = BlendOver(source[1], frame_row[1], source[3]);
          frame_row[2] = BlendOver(source[2], frame_row[2], source[3]);
          break;
        case CursorPixelOp::kInvert:
          frame_row[0] = static_cast<std::uint8_t>(255u - frame_row[0]);
          frame_row[1] = static_cast<std::uint8_t>(255u - frame_row[1]);
          frame_row[2] = static_cast<std::uint8_t>(255u - frame_row[2]);
          break;
      }
    }
  }
  return true;
}

}  // namespace media
}  // namespace nycdesk
