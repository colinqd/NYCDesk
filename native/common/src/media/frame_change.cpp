// 帧变化检测实现：降采样亮度格 + 脏块计数 + 脏区包围盒。
//
// 采样与代价：每个格子取至多 4x4 个均匀分布的采样点求平均亮度。1080p / 16px 块 =
// 120x68 格 × 16 点 ≈ 13 万次采样，单帧约 0.2ms —— 远低于一次 BitBlt/一次 NV12 转换，
// 因此可以放在编码前的每一帧上，不需要「每 N 帧才检测一次」这种会让静止判定变钝的省法。

#include "nycdesk/media/frame_change.hpp"

#include <cstdlib>

namespace nycdesk {
namespace media {
namespace {

// BT.601 系的整数亮度权重（与 black_frame.cpp 同口径）：只用于**比较**，
// 绝对值不重要，重要的是三端一致且不引入浮点。
inline std::uint32_t LumaOf(const std::uint8_t* bgra) noexcept {
  return (77u * bgra[2] + 150u * bgra[1] + 29u * bgra[0]) >> 8;
}

inline std::uint32_t AlignUp(std::uint32_t value, std::uint32_t align) noexcept {
  if (align == 0) {
    return value;
  }
  return ((value + align - 1) / align) * align;
}

inline std::uint32_t AlignDown(std::uint32_t value, std::uint32_t align) noexcept {
  if (align == 0) {
    return value;
  }
  return (value / align) * align;
}

}  // namespace

FrameChangeDetector::FrameChangeDetector() = default;

FrameChangeDetector::FrameChangeDetector(const ChangeConfig& config) : config_(config) {
  // 两个零值都只有一种合理解释，这里直接夹住而不是让调用方在 Analyze 里踩到
  // 「除零」或「永远有变化」：块边长 0 会让网格无穷大，脏块阈值 0 会让每一帧都算变化。
  if (config_.cell_px == 0) {
    config_.cell_px = 16;
  }
  if (config_.min_dirty_blocks == 0) {
    config_.min_dirty_blocks = 1;
  }
}

void FrameChangeDetector::BuildGrid(const std::uint8_t* bgra, std::uint32_t width,
                                    std::uint32_t height, std::uint32_t stride) noexcept {
  const std::uint32_t cell = config_.cell_px;
  grid_width_ = (width + cell - 1) / cell;
  grid_height_ = (height + cell - 1) / cell;
  current_.assign(static_cast<std::size_t>(grid_width_) * grid_height_, 0);

  for (std::uint32_t cy = 0; cy < grid_height_; ++cy) {
    const std::uint32_t y0 = cy * cell;
    const std::uint32_t y1 = (y0 + cell < height) ? (y0 + cell) : height;
    const std::uint32_t step_y = ((y1 - y0) / 4u) > 0 ? ((y1 - y0) / 4u) : 1u;
    for (std::uint32_t cx = 0; cx < grid_width_; ++cx) {
      const std::uint32_t x0 = cx * cell;
      const std::uint32_t x1 = (x0 + cell < width) ? (x0 + cell) : width;
      const std::uint32_t step_x = ((x1 - x0) / 4u) > 0 ? ((x1 - x0) / 4u) : 1u;
      std::uint32_t sum = 0;
      std::uint32_t samples = 0;
      for (std::uint32_t y = y0; y < y1; y += step_y) {
        const std::uint8_t* row = bgra + static_cast<std::size_t>(y) * stride;
        for (std::uint32_t x = x0; x < x1; x += step_x) {
          sum += LumaOf(row + static_cast<std::size_t>(x) * 4u);
          ++samples;
        }
      }
      current_[static_cast<std::size_t>(cy) * grid_width_ + cx] =
          static_cast<std::uint8_t>(samples == 0 ? 0 : (sum + samples / 2) / samples);
    }
  }
}

ChangeResult FrameChangeDetector::Analyze(const std::uint8_t* bgra, std::uint32_t width,
                                          std::uint32_t height, std::uint32_t stride) noexcept {
  ChangeResult result{};
  if (bgra == nullptr || width == 0 || height == 0 || stride < width * 4u) {
    return result;  // 「没测」而不是「没变」：基线保持原样，调用方按错误路径处理
  }

  const bool size_changed = width != frame_width_ || height != frame_height_;
  BuildGrid(bgra, width, height, stride);
  frame_width_ = width;
  frame_height_ = height;
  result.total_blocks = static_cast<std::uint32_t>(current_.size());

  // 首帧/尺寸变化/从未 Commit：没有可比的基线，结论只能是「必须发一帧」。
  if (!baseline_valid_ || size_changed || baseline_.size() != current_.size()) {
    baseline_valid_ = false;
    static_streak_ = 0;
    result.changed = true;
    return result;
  }

  std::uint32_t dirty = 0;
  std::uint32_t min_x = 0xFFFFFFFFu;
  std::uint32_t min_y = 0xFFFFFFFFu;
  std::uint32_t max_x = 0;
  std::uint32_t max_y = 0;
  for (std::uint32_t cy = 0; cy < grid_height_; ++cy) {
    const std::size_t row = static_cast<std::size_t>(cy) * grid_width_;
    for (std::uint32_t cx = 0; cx < grid_width_; ++cx) {
      const int diff = static_cast<int>(current_[row + cx]) - static_cast<int>(baseline_[row + cx]);
      if (std::abs(diff) <= static_cast<int>(config_.cell_threshold)) {
        continue;
      }
      ++dirty;
      if (cx < min_x) {
        min_x = cx;
      }
      if (cy < min_y) {
        min_y = cy;
      }
      if (cx > max_x) {
        max_x = cx;
      }
      if (cy > max_y) {
        max_y = cy;
      }
    }
  }

  result.dirty_blocks = dirty;
  result.dirty_ratio =
      result.total_blocks == 0 ? 0.0
                               : static_cast<double>(dirty) / static_cast<double>(result.total_blocks);
  result.changed = dirty >= config_.min_dirty_blocks;
  if (!result.changed) {
    ++static_streak_;
    return result;
  }

  static_streak_ = 0;
  const std::uint32_t cell = config_.cell_px;
  const std::uint32_t align = config_.roi_align;
  const std::uint32_t px0 = AlignDown(min_x * cell, align);
  const std::uint32_t py0 = AlignDown(min_y * cell, align);
  std::uint32_t px1 = AlignUp((max_x + 1u) * cell, align);
  std::uint32_t py1 = AlignUp((max_y + 1u) * cell, align);
  if (px1 > width) {
    px1 = width;
  }
  if (py1 > height) {
    py1 = height;
  }
  result.roi_x = px0;
  result.roi_y = py0;
  result.roi_width = (px1 > px0) ? (px1 - px0) : 0;
  result.roi_height = (py1 > py0) ? (py1 - py0) : 0;
  return result;
}

void FrameChangeDetector::Commit() noexcept {
  if (current_.empty()) {
    return;
  }
  baseline_ = current_;
  baseline_valid_ = true;
}

void FrameChangeDetector::Reset() noexcept {
  baseline_.clear();
  current_.clear();
  baseline_valid_ = false;
  static_streak_ = 0;
  grid_width_ = 0;
  grid_height_ = 0;
  frame_width_ = 0;
  frame_height_ = 0;
}

}  // namespace media
}  // namespace nycdesk
