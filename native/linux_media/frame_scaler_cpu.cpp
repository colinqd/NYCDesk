#include "frame_scaler_cpu.hpp"

#include <cstring>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace media {
namespace {

// 16.16 定点采样：双线性的权重、坐标与越界钳位都在整数域里算完。
// 为什么不用浮点：每像素两次乘加在 1080p 上是 2M 次运算，x86 的浮点没有明显劣势，
// 但采样累加**必须**在同一套算术下可复现（同一帧在两个编译器下逐像素相同），定点
// 避开 -ffast-math 与 FMA 合并带来的末位差。
constexpr std::uint32_t kOne = 1u << 16;

std::uint32_t AxisStep(std::uint32_t src_extent, std::uint32_t out_extent) {
  // 像素中心对齐：源坐标 = (o + 0.5) * src / out - 0.5，再乘 65536。
  // 直接按 o * src / out 会让缩小后的画面整体向左上偏半个源像素。
  if (out_extent == 0) {
    return 0;
  }
  return static_cast<std::uint32_t>(static_cast<std::uint64_t>(src_extent) * kOne / out_extent);
}

std::uint32_t ClampTo(std::uint32_t value, std::uint32_t limit) {
  return value < limit ? value : limit - 1;
}

// 一个输出像素：双线性采样（源坐标是 16.16 定点）。
inline void SampleBilinear(const std::uint8_t* row0, const std::uint8_t* row1,
                           std::uint32_t src_width, std::uint32_t fx, std::uint32_t fy,
                           std::uint8_t* dst) {
  const std::uint32_t x0 = fx >> 16;
  const std::uint32_t x1 = ClampTo(x0 + 1u, src_width);
  const std::uint32_t wx = fx & (kOne - 1u);
  const std::uint32_t wy = fy & (kOne - 1u);
  const std::uint8_t* a = row0 + static_cast<std::size_t>(x0) * 4u;
  const std::uint8_t* b = row0 + static_cast<std::size_t>(x1) * 4u;
  const std::uint8_t* c = row1 + static_cast<std::size_t>(x0) * 4u;
  const std::uint8_t* d = row1 + static_cast<std::size_t>(x1) * 4u;
  for (std::uint32_t channel = 0; channel < 4u; ++channel) {
    const std::uint32_t top = (static_cast<std::uint32_t>(a[channel]) * (kOne - wx) +
                               static_cast<std::uint32_t>(b[channel]) * wx) >>
                             16;
    const std::uint32_t bottom = (static_cast<std::uint32_t>(c[channel]) * (kOne - wx) +
                                  static_cast<std::uint32_t>(d[channel]) * wx) >>
                                 16;
    dst[channel] = static_cast<std::uint8_t>((top * (kOne - wy) + bottom * wy) >> 16);
  }
}

}  // namespace

CpuFrameScaler::~CpuFrameScaler() { Shutdown(); }

void CpuFrameScaler::Shutdown() {
  buffer_.clear();
  buffer_.shrink_to_fit();
  width_ = 0;
  height_ = 0;
}

bool CpuFrameScaler::EnsureBuffer(std::uint32_t width, std::uint32_t height) {
  if (width == width_ && height == height_ && !buffer_.empty()) {
    return true;
  }
  const std::size_t bytes = static_cast<std::size_t>(width) * 4u * static_cast<std::size_t>(height);
  buffer_.assign(bytes, 0);
  width_ = width;
  height_ = height;
  return true;
}

Status CpuFrameScaler::Scale(const std::uint8_t* src, std::uint32_t src_width,
                             std::uint32_t src_height, std::uint32_t src_stride,
                             const SourceRegion& region, std::uint32_t out_width,
                             std::uint32_t out_height, FrameBuffer* out) {
  if (out == nullptr || src == nullptr) {
    return Status::InvalidArgument;
  }
  if (src_width == 0 || src_height == 0 || region.width == 0 || region.height == 0) {
    return Status::InvalidArgument;
  }
  if (out_width == 0 || out_height == 0) {
    return Status::InvalidArgument;
  }
  // 越界的 region 不能"裁到画面内"：调用方据此认为发出去的正是它要的那一块，
  // 而实际少了一列/一行会让 1:1 的逐像素比对整体错位。
  if (region.x >= src_width || region.y >= src_height ||
      region.width > src_width - region.x || region.height > src_height - region.y) {
    return Status::InvalidArgument;
  }
  if (src_stride < static_cast<std::uint32_t>(src_width) * 4u) {
    return Status::InvalidArgument;
  }
  if (!EnsureBuffer(out_width, out_height)) {
    return Status::Internal;
  }

  const std::uint8_t* base = src + static_cast<std::size_t>(region.y) * src_stride +
                             static_cast<std::size_t>(region.x) * 4u;
  const std::size_t out_stride = static_cast<std::size_t>(out_width) * 4u;
  std::uint8_t* dst = buffer_.data();

  if (out_width == region.width && out_height == region.height) {
    // 1:1 直出：逐行拷贝，不经过任何滤波 —— 这条分支的逐字节正确性是 1:1 判据的地基。
    for (std::uint32_t y = 0; y < out_height; ++y) {
      std::memcpy(dst + static_cast<std::size_t>(y) * out_stride,
                  base + static_cast<std::size_t>(y) * src_stride, out_stride);
    }
  } else {
    const std::uint32_t step_x = AxisStep(region.width, out_width);
    const std::uint32_t step_y = AxisStep(region.height, out_height);
    for (std::uint32_t y = 0; y < out_height; ++y) {
      // 行坐标也只算一次：内层循环里只做采样（1080p→960 是 2M 像素/帧，30fps）。
      const std::uint32_t fy_raw = y * step_y + step_y / 2u;
      const std::uint32_t y0 = ClampTo(fy_raw >> 16, region.height);
      const std::uint32_t y1 = ClampTo(y0 + 1u, region.height);
      const std::uint8_t* row0 = base + static_cast<std::size_t>(y0) * src_stride;
      const std::uint8_t* row1 = base + static_cast<std::size_t>(y1) * src_stride;
      std::uint8_t* dst_row = dst + static_cast<std::size_t>(y) * out_stride;
      for (std::uint32_t x = 0; x < out_width; ++x) {
        const std::uint32_t fx = x * step_x + step_x / 2u;
        SampleBilinear(row0, row1, region.width, fx, fy_raw, dst_row + static_cast<std::size_t>(x) * 4u);
      }
    }
  }

  out->data = dst;
  out->stride = out_stride;
  out->size = out_stride * static_cast<std::size_t>(out_height);
  out->capacity = out->size;
  out->width = static_cast<std::uint16_t>(out_width);
  out->height = static_cast<std::uint16_t>(out_height);
  out->format = PixelFmt::BGRA8;
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
