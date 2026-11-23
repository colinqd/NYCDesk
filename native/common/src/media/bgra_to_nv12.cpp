// BGRA8 → NV12 的纯算术实现。公式与限制见 color_convert.hpp 文件头。
//
// 性能取向：逐像素只做乘加与移位，不做浮点；UV 用 2×2 块平均，避免边缘色渗。
// 每个分支先做完整参数校验，再进入写循环 —— 中途失败会留下半张图，比直接拒绝更糟。

#include "nycdesk/media/color_convert.hpp"

namespace nycdesk {
namespace media {
namespace {

// BT.601 limited 系数的 8 位定点近似（与 libyuv/ffmpeg 常用值一致）。
constexpr int kYB = 25;
constexpr int kYG = 129;
constexpr int kYR = 66;
constexpr int kUB = 112;
constexpr int kUG = -74;
constexpr int kUR = -38;
constexpr int kVB = -18;
constexpr int kVG = -94;
constexpr int kVR = 112;

inline std::uint8_t ClampByte(int value) noexcept {
  if (value < 0) {
    return 0;
  }
  if (value > 255) {
    return 255;
  }
  return static_cast<std::uint8_t>(value);
}

inline std::uint8_t Luma(int r, int g, int b) noexcept {
  return ClampByte(((kYR * r + kYG * g + kYB * b + 128) >> 8) + 16);
}

inline std::uint8_t ChromaU(int r, int g, int b) noexcept {
  return ClampByte(((kUR * r + kUG * g + kUB * b + 128) >> 8) + 128);
}

inline std::uint8_t ChromaV(int r, int g, int b) noexcept {
  return ClampByte(((kVR * r + kVG * g + kVB * b + 128) >> 8) + 128);
}

}  // namespace

bool ComputeNv12Layout(std::uint32_t width, std::uint32_t height, Nv12Layout* out) noexcept {
  if (out == nullptr) {
    return false;
  }
  const std::uint32_t even_width = width & ~1u;
  const std::uint32_t even_height = height & ~1u;
  if (even_width == 0 || even_height == 0) {
    return false;
  }
  const std::size_t y_bytes = static_cast<std::size_t>(even_width) * even_height;
  out->width = even_width;
  out->height = even_height;
  out->y_stride = even_width;
  out->y_offset = 0;
  out->uv_offset = y_bytes;
  out->size = y_bytes + static_cast<std::size_t>(even_width) * (even_height / 2);
  return true;
}

Status BgraToNv12(ByteSpan bgra, std::uint32_t bgra_stride, std::uint32_t width, std::uint32_t height,
                  std::uint8_t* out, std::size_t out_capacity) noexcept {
  if (bgra.data == nullptr || out == nullptr) {
    return Status::InvalidArgument;
  }
  Nv12Layout layout{};
  if (!ComputeNv12Layout(width, height, &layout)) {
    return Status::InvalidArgument;
  }
  // stride 按**调用方声明的宽度**校验：小 stride 会让每行少读像素，等于静默错位。
  if (bgra_stride < static_cast<std::uint64_t>(width) * 4u) {
    return Status::InvalidArgument;
  }
  const std::size_t row_bytes = static_cast<std::size_t>(layout.width) * 4u;
  const std::size_t needed_rows = static_cast<std::size_t>(layout.height - 1) * bgra_stride + row_bytes;
  if (bgra.size < needed_rows) {
    return Status::InvalidArgument;
  }
  if (out_capacity < layout.size) {
    return Status::InvalidArgument;
  }

  std::uint8_t* const y_plane = out + layout.y_offset;
  std::uint8_t* const uv_plane = out + layout.uv_offset;

  for (std::uint32_t row = 0; row < layout.height; ++row) {
    const std::uint8_t* const src = bgra.data + static_cast<std::size_t>(row) * bgra_stride;
    std::uint8_t* const dst = y_plane + static_cast<std::size_t>(row) * layout.y_stride;
    for (std::uint32_t col = 0; col < layout.width; ++col) {
      const std::uint8_t* const px = src + static_cast<std::size_t>(col) * 4u;
      dst[col] = Luma(px[2], px[1], px[0]);  // BGRA：B=0, G=1, R=2
    }
  }

  for (std::uint32_t row = 0; row < layout.height / 2; ++row) {
    const std::uint8_t* const src0 = bgra.data + static_cast<std::size_t>(row * 2) * bgra_stride;
    const std::uint8_t* const src1 = src0 + bgra_stride;
    std::uint8_t* const dst = uv_plane + static_cast<std::size_t>(row) * layout.y_stride;
    for (std::uint32_t col = 0; col < layout.width / 2; ++col) {
      const std::uint8_t* const p0 = src0 + static_cast<std::size_t>(col * 2) * 4u;
      const std::uint8_t* const p1 = p0 + 4u;
      const std::uint8_t* const p2 = src1 + static_cast<std::size_t>(col * 2) * 4u;
      const std::uint8_t* const p3 = p2 + 4u;
      // 2×2 块平均（+2 做四舍五入），再套 UV 系数。
      const int b = (p0[0] + p1[0] + p2[0] + p3[0] + 2) >> 2;
      const int g = (p0[1] + p1[1] + p2[1] + p3[1] + 2) >> 2;
      const int r = (p0[2] + p1[2] + p2[2] + p3[2] + 2) >> 2;
      dst[col * 2] = ChromaU(r, g, b);
      dst[col * 2 + 1] = ChromaV(r, g, b);
    }
  }

  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
