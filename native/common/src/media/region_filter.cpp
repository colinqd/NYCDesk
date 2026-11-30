// 区域处理实现：3x3 邻域 + 两行滚动原图缓冲。
//
// 为什么要「原图滚动缓冲」而不是整帧拷贝：1080p BGRA 是 8 MB，逐帧整帧拷贝在 30fps 下
// 等于每秒 240 MB 的内存流量。而 3x3 邻域只需要上一行与当前行的**原始**像素（当前行被就地
// 改写之后就不能再读它当左邻了），两行缓冲加起来 16 KB，缓存友好。

#include "nycdesk/media/region_filter.hpp"

#include <cstring>
#include <utility>
#include <vector>

namespace nycdesk {
namespace media {
namespace {

inline std::uint8_t ClampByte(int value) noexcept {
  if (value < 0) {
    return 0;
  }
  if (value > 255) {
    return 255;
  }
  return static_cast<std::uint8_t>(value);
}

}  // namespace

std::uint64_t ApplyRegionFilter(const TextMask& mask, const RegionFilterConfig& config,
                                std::uint8_t* bgra, std::uint32_t width, std::uint32_t height,
                                std::uint32_t stride) noexcept {
  if (bgra == nullptr || width == 0 || height == 0 || stride < width * 4u || !config.active()) {
    return 0;
  }
  const std::uint32_t cell = mask.cell_px();
  if (cell == 0) {
    return 0;
  }
  const std::uint32_t cols = (width + cell - 1) / cell;
  const std::uint32_t rows = (height + cell - 1) / cell;
  if (mask.cols() != cols || mask.rows() != rows) {
    return 0;  // 掩码与帧不是同一套网格：宁可不动，也不要拿着错位的块去锐化
  }

  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4u;
  std::vector<std::uint8_t> previous_row(row_bytes, 0);
  std::vector<std::uint8_t> current_row(row_bytes, 0);
  std::uint64_t changed = 0;

  for (std::uint32_t y = 0; y < height; ++y) {
    std::uint8_t* out = bgra + static_cast<std::size_t>(y) * stride;
    std::memcpy(current_row.data(), out, row_bytes);
    const std::uint8_t* up = (y > 0) ? previous_row.data() : current_row.data();
    const std::uint8_t* down =
        (y + 1 < height) ? (bgra + static_cast<std::size_t>(y + 1) * stride) : current_row.data();
    const std::uint32_t cy = y / cell;

    for (std::uint32_t x = 0; x < width; ++x) {
      const bool text = mask.cell_is_text(x / cell, cy);
      const std::uint8_t strength = text ? config.text_sharpen : config.background_smooth;
      if (strength == 0) {
        continue;
      }
      const std::size_t offset = static_cast<std::size_t>(x) * 4u;
      const std::size_t left = (x > 0) ? offset - 4u : offset;
      const std::size_t right = (x + 1 < width) ? offset + 4u : offset;
      for (std::size_t channel = 0; channel < 3; ++channel) {
        const int centre = current_row[offset + channel];
        const int l = current_row[left + channel];
        const int r = current_row[right + channel];
        const int u = up[offset + channel];
        const int d = down[offset + channel];
        int value = centre;
        if (text) {
          // 非锐化掩模：p + k*(p - blur)，blur 取四邻平均。
          const int blur = (l + r + u + d + 2) / 4;
          const int delta = centre - blur;
          value = centre + (strength >= 2 ? delta : delta / 2);
        } else {
          // 盒式平均（8 个样本：四邻 + 中心权重 4），strength 2 再与中心混合一次。
          value = (centre * 4 + l + r + u + d + 4) / 8;
          if (strength >= 2) {
            value = (value + centre + 1) / 2;
          }
        }
        out[offset + channel] = ClampByte(value);
      }
      ++changed;
    }
    previous_row.swap(current_row);
  }
  return changed;
}

}  // namespace media
}  // namespace nycdesk
