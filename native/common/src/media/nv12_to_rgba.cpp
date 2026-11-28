// NV12 → RGBA8（BT.601 limited，整数近似）。
//
// 为什么在 common：Linux 的软件解码器给 NV12，Flutter 的图像管线只吃 RGBA8888。
// 这条转换放在平台层的话，将来 Android/Windows 各写一份，三端颜色就会不一致，
// 而这种偏差在小窗口里几乎看不出来、在大面积渐变上才暴露。
//
// 公式与 BgraToNv12 同源（BT.601 limited：Y 16..235、UV 16..240），逆变换系数取整数近似。
// 零分配、不越界：所有尺寸与容量先校验，任何一条不成立都返回 InvalidArgument。

#include "nycdesk/media/color_convert.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace media {
namespace {

std::uint8_t Clamp8(int value) noexcept {
  if (value < 0) {
    return 0;
  }
  if (value > 255) {
    return 255;
  }
  return static_cast<std::uint8_t>(value);
}

}  // namespace

Status Nv12ToRgba(ByteSpan nv12, std::uint32_t nv12_stride, std::uint32_t width, std::uint32_t height,
                  std::uint8_t* rgba, std::size_t rgba_capacity, std::uint32_t rgba_stride) noexcept {
  // 奇数宽高先向下取偶：NV12 的 UV 平面是按 2x2 块组织的，奇数尺寸没有定义。
  const std::uint32_t even_width = width & ~1u;
  const std::uint32_t even_height = height & ~1u;
  if (rgba == nullptr || even_width == 0 || even_height == 0) {
    return Status::InvalidArgument;
  }
  if (nv12_stride < even_width || rgba_stride < even_width * 4u) {
    return Status::InvalidArgument;
  }
  if (nv12.data == nullptr) {
    return Status::InvalidArgument;
  }
  const std::size_t y_size = static_cast<std::size_t>(nv12_stride) * even_height;
  const std::size_t uv_rows = even_height / 2u;
  if (nv12.size < y_size + static_cast<std::size_t>(nv12_stride) * uv_rows) {
    return Status::InvalidArgument;
  }
  if (rgba_capacity < static_cast<std::size_t>(rgba_stride) * even_height) {
    return Status::InvalidArgument;
  }

  const std::uint8_t* y_plane = nv12.data;
  const std::uint8_t* uv_plane = nv12.data + y_size;
  for (std::uint32_t row = 0; row < even_height; ++row) {
    const std::uint8_t* y_row = y_plane + static_cast<std::size_t>(row) * nv12_stride;
    const std::uint8_t* uv_row = uv_plane + static_cast<std::size_t>(row / 2u) * nv12_stride;
    std::uint8_t* out_row = rgba + static_cast<std::size_t>(row) * rgba_stride;
    for (std::uint32_t column = 0; column < even_width; ++column) {
      const int c = static_cast<int>(y_row[column]) - 16;
      const int d = static_cast<int>(uv_row[(column & ~1u)]) - 128;      // U
      const int e = static_cast<int>(uv_row[(column & ~1u) + 1u]) - 128;  // V
      const int scaled = 298 * c;
      out_row[column * 4u + 0u] = Clamp8((scaled + 409 * e + 128) >> 8);
      out_row[column * 4u + 1u] = Clamp8((scaled - 100 * d - 208 * e + 128) >> 8);
      out_row[column * 4u + 2u] = Clamp8((scaled + 516 * d + 128) >> 8);
      out_row[column * 4u + 3u] = 0xFF;
    }
  }
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
