// 帧变化检测实现：降采样亮度格（快路径）+ 采样点 RGB 复核（候选静止态）+ 脏区几何。
//
// 采样与代价：每个格子取至多 5x5 个均匀分布的采样点。1080p / 16px 块 = 120x68 格 × 25 点
// ≈ 20 万次采样，单帧约 0.3ms —— 仍低于一次 BitBlt/一次 NV12 转换，因此可以放在编码前的
// 每一帧上，不需要「每 N 帧才检测一次」这种会让静止判定变钝的省法。像素级复核只在候选
// 静止态跑，开销是 8160 格 × 25 点 × 3 通道的比较，约 0.2ms/帧（实测数字见报告）。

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

inline std::uint32_t AbsDiff(std::uint32_t a, std::uint32_t b) noexcept {
  return a > b ? a - b : b - a;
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
  if (config_.edge_min_blocks == 0) {
    config_.edge_min_blocks = 1;
  }
}

void FrameChangeDetector::BuildGrid(const std::uint8_t* bgra, std::uint32_t width,
                                    std::uint32_t height, std::uint32_t stride) noexcept {
  const std::uint32_t cell = config_.cell_px;
  grid_width_ = (width + cell - 1) / cell;
  grid_height_ = (height + cell - 1) / cell;
  const std::size_t cells = static_cast<std::size_t>(grid_width_) * grid_height_;
  current_.assign(cells, 0);
  current_signature_.assign(cells * kSamplesPerCell * 3u, 0);

  for (std::uint32_t cy = 0; cy < grid_height_; ++cy) {
    const std::uint32_t y0 = cy * cell;
    const std::uint32_t y1 = (y0 + cell < height) ? (y0 + cell) : height;
    const std::uint32_t step_y = ((y1 - y0) / kSamplesPerSide) > 0 ? ((y1 - y0) / kSamplesPerSide) : 1u;
    for (std::uint32_t cx = 0; cx < grid_width_; ++cx) {
      const std::uint32_t x0 = cx * cell;
      const std::uint32_t x1 = (x0 + cell < width) ? (x0 + cell) : width;
      const std::uint32_t step_x = ((x1 - x0) / kSamplesPerSide) > 0 ? ((x1 - x0) / kSamplesPerSide) : 1u;
      const std::size_t index = static_cast<std::size_t>(cy) * grid_width_ + cx;
      std::uint8_t* signature = current_signature_.data() + index * kSamplesPerCell * 3u;
      std::uint32_t sum = 0;
      std::uint32_t samples = 0;
      for (std::uint32_t sy = 0; sy < kSamplesPerSide; ++sy) {
        const std::uint32_t y = y0 + sy * step_y;
        if (y >= y1) {
          continue;
        }
        const std::uint8_t* row = bgra + static_cast<std::size_t>(y) * stride;
        for (std::uint32_t sx = 0; sx < kSamplesPerSide; ++sx) {
          const std::uint32_t x = x0 + sx * step_x;
          if (x >= x1) {
            continue;
          }
          const std::uint8_t* pixel = row + static_cast<std::size_t>(x) * 4u;
          // 签名与亮度取自同一批采样点：复核的是「主控端看到的那几个像素」，
          // 与格均值口径一致，不会出现「均值没变、签名变了」这种两套判据打架的情况。
          signature[samples * 3u + 0u] = pixel[0];
          signature[samples * 3u + 1u] = pixel[1];
          signature[samples * 3u + 2u] = pixel[2];
          sum += LumaOf(pixel);
          ++samples;
        }
      }
      current_[index] = static_cast<std::uint8_t>(samples == 0 ? 0 : (sum + samples / 2) / samples);
    }
  }
}

void FrameChangeDetector::ComputeGeometry(std::uint32_t width, std::uint32_t height) noexcept {
  const std::uint32_t gw = grid_width_;
  const std::uint32_t gh = grid_height_;
  if (gw == 0 || gh == 0) {
    return;
  }
  const std::size_t cells = static_cast<std::size_t>(gw) * gh;

  std::uint32_t dirty_cells = 0;
  std::uint64_t dirty_area = 0;
  std::uint32_t min_cx = gw;
  std::uint32_t min_cy = gh;
  std::uint32_t max_cx = 0;
  std::uint32_t max_cy = 0;
  std::uint64_t magnitude_sum = 0;

  const std::uint32_t cell = config_.cell_px;
  for (std::uint32_t cy = 0; cy < gh; ++cy) {
    const std::uint32_t y0 = cy * cell;
    const std::uint32_t y1 = (y0 + cell < height) ? (y0 + cell) : height;
    for (std::uint32_t cx = 0; cx < gw; ++cx) {
      const std::size_t index = static_cast<std::size_t>(cy) * gw + cx;
      if (dirty_mask_[index] == 0) {
        continue;
      }
      const std::uint32_t x0 = cx * cell;
      const std::uint32_t x1 = (x0 + cell < width) ? (x0 + cell) : width;
      ++dirty_cells;
      dirty_area += static_cast<std::uint64_t>(x1 - x0) * static_cast<std::uint64_t>(y1 - y0);
      magnitude_sum += magnitude_[index];
      if (cx < min_cx) {
        min_cx = cx;
      }
      if (cy < min_cy) {
        min_cy = cy;
      }
      if (cx > max_cx) {
        max_cx = cx;
      }
      if (cy > max_cy) {
        max_cy = cy;
      }
    }
  }

  // 连通域：8 邻域，显式栈洪水填充。用 label 把已访问的脏块改成 2，
  // 这样 dirty_mask_ 之后还能当「脏」用（非 0），不需要第二份标记数组。
  std::uint32_t regions = 0;
  flood_stack_.clear();
  for (std::uint32_t cy = 0; cy < gh; ++cy) {
    for (std::uint32_t cx = 0; cx < gw; ++cx) {
      const std::size_t seed = static_cast<std::size_t>(cy) * gw + cx;
      if (dirty_mask_[seed] != 1) {
        continue;
      }
      ++regions;
      dirty_mask_[seed] = 2;
      flood_stack_.push_back(static_cast<std::uint32_t>(seed));
      while (!flood_stack_.empty()) {
        const std::uint32_t index = flood_stack_.back();
        flood_stack_.pop_back();
        const std::uint32_t x = index % gw;
        const std::uint32_t y = index / gw;
        for (int dy = -1; dy <= 1; ++dy) {
          for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) {
              continue;
            }
            const int nx = static_cast<int>(x) + dx;
            const int ny = static_cast<int>(y) + dy;
            if (nx < 0 || ny < 0 || nx >= static_cast<int>(gw) || ny >= static_cast<int>(gh)) {
              continue;
            }
            const std::size_t neighbour =
                static_cast<std::size_t>(ny) * gw + static_cast<std::uint32_t>(nx);
            if (dirty_mask_[neighbour] != 1) {
              continue;
            }
            dirty_mask_[neighbour] = 2;
            flood_stack_.push_back(static_cast<std::uint32_t>(neighbour));
          }
        }
      }
    }
  }

  const double frame_area = static_cast<double>(width) * static_cast<double>(height);
  ChangeResult& out = pending_;
  out.dirty_block_count = dirty_cells;
  out.total_blocks = static_cast<std::uint32_t>(cells);
  out.dirty_regions_count = regions;
  out.dirty_area_ratio = frame_area <= 0.0 ? 0.0 : static_cast<double>(dirty_area) / frame_area;
  out.dirty_motion_score =
      dirty_cells == 0 ? 0.0
                       : (static_cast<double>(magnitude_sum) / static_cast<double>(dirty_cells)) / 255.0;

  if (dirty_cells == 0) {
    out.dirty_bbox_x = 0;
    out.dirty_bbox_y = 0;
    out.dirty_bbox_width = 0;
    out.dirty_bbox_height = 0;
    out.dirty_bbox_area_ratio = 0.0;
    out.dirty_bbox_full_frame = false;
    return;
  }

  const std::uint32_t align = config_.bbox_align;
  const std::uint32_t px0 = AlignDown(min_cx * cell, align);
  const std::uint32_t py0 = AlignDown(min_cy * cell, align);
  std::uint32_t px1 = AlignUp((max_cx + 1u) * cell, align);
  std::uint32_t py1 = AlignUp((max_cy + 1u) * cell, align);
  if (px1 > width) {
    px1 = width;
  }
  if (py1 > height) {
    py1 = height;
  }
  out.dirty_bbox_x = px0;
  out.dirty_bbox_y = py0;
  out.dirty_bbox_width = (px1 > px0) ? (px1 - px0) : 0;
  out.dirty_bbox_height = (py1 > py0) ? (py1 - py0) : 0;
  out.dirty_bbox_area_ratio =
      frame_area <= 0.0 ? 0.0 : (static_cast<double>(px1 - px0) * static_cast<double>(py1 - py0)) /
                                    frame_area;
  // 包围盒失真：两角各一块脏，包围盒就盖住大半屏。这种包围盒没有信息量，
  // 报整帧并让调用方走全画面路径 —— 而不是悄悄把一个错误的局部范围交给下游。
  const bool scattered = out.dirty_regions_count >= config_.scattered_min_regions &&
                         out.dirty_area_ratio > 0.0 &&
                         out.dirty_bbox_area_ratio > out.dirty_area_ratio * config_.scattered_bbox_gain;
  if (scattered) {
    out.dirty_bbox_x = 0;
    out.dirty_bbox_y = 0;
    out.dirty_bbox_width = width;
    out.dirty_bbox_height = height;
    out.dirty_bbox_area_ratio = 1.0;
  }
  out.dirty_bbox_full_frame = scattered;
}

ChangeResult FrameChangeDetector::Analyze(const std::uint8_t* bgra, std::uint32_t width,
                                          std::uint32_t height, std::uint32_t stride) noexcept {
  pending_ = ChangeResult{};
  if (bgra == nullptr || width == 0 || height == 0 || stride < width * 4u) {
    return pending_;  // 「没测」而不是「没变」：基线保持原样，调用方按错误路径处理
  }

  const bool size_changed = width != frame_width_ || height != frame_height_;
  BuildGrid(bgra, width, height, stride);
  frame_width_ = width;
  frame_height_ = height;
  const std::size_t cells = current_.size();
  dirty_mask_.assign(cells, 0);
  magnitude_.assign(cells, 0);
  pending_.total_blocks = static_cast<std::uint32_t>(cells);

  // 首帧/尺寸变化/从未 Commit：没有可比的基线，结论只能是「必须发一帧」。
  if (!baseline_valid_ || size_changed || baseline_.size() != current_.size() ||
      baseline_signature_.size() != current_signature_.size()) {
    baseline_valid_ = false;
    static_streak_ = 0;
    pending_.changed = true;
    return pending_;
  }

  std::uint32_t dirty = 0;
  for (std::size_t index = 0; index < cells; ++index) {
    const std::uint32_t diff =
        AbsDiff(current_[index], baseline_[index]);
    if (diff <= config_.cell_threshold) {
      continue;
    }
    dirty_mask_[index] = 1;
    magnitude_[index] = static_cast<std::uint8_t>(diff > 255u ? 255u : diff);
    ++dirty;
  }

  if (dirty < config_.min_dirty_blocks) {
    // 候选静止态：格级平均看不见「细线移动 / 小字变色 / 小动画」。拿同一批采样点的 RGB
    // 逐点复核，任一通道差 ≥ edge_threshold 的格算边缘脏块。
    pending_.edge_checked = true;
    // edge_block_count 只记**复核新发现**的块：把格级已经判脏的块也算进来，就看不出
    // 「这一步到底救回了什么」了（用例里正是靠 edge == dirty 证明格级一个都没看见）。
    std::uint32_t edge_found = 0;
    std::uint32_t total_dirty = dirty;
    for (std::size_t index = 0; index < cells; ++index) {
      if (dirty_mask_[index] != 0) {
        continue;
      }
      const std::uint8_t* now = current_signature_.data() + index * kSamplesPerCell * 3u;
      const std::uint8_t* was = baseline_signature_.data() + index * kSamplesPerCell * 3u;
      std::uint32_t worst = 0;
      for (std::uint32_t sample = 0; sample < kSamplesPerCell * 3u; ++sample) {
        const std::uint32_t diff = AbsDiff(now[sample], was[sample]);
        if (diff > worst) {
          worst = diff;
        }
      }
      if (worst < config_.edge_threshold) {
        continue;
      }
      dirty_mask_[index] = 1;
      magnitude_[index] = static_cast<std::uint8_t>(worst > 255u ? 255u : worst);
      ++edge_found;
      ++total_dirty;
    }
    pending_.edge_block_count = edge_found;
    if (total_dirty >= config_.edge_min_blocks) {
      pending_.changed = true;
      static_streak_ = 0;
      ComputeGeometry(width, height);
      return pending_;
    }
    ++static_streak_;
    // 没变：把计数报出去（观测用），但包围盒保持 0 —— 「没有脏区」比「有一个假脏区」干净。
    pending_.dirty_block_count = dirty;
    pending_.dirty_motion_score = 0.0;
    pending_.dirty_regions_count = 0;
    pending_.dirty_area_ratio = 0.0;
    pending_.dirty_bbox_area_ratio = 0.0;
    return pending_;
  }

  pending_.changed = true;
  static_streak_ = 0;
  ComputeGeometry(width, height);
  return pending_;
}

void FrameChangeDetector::Commit() noexcept {
  if (current_.empty()) {
    return;
  }
  // 交换而不是拷贝：1080p 下亮度格 8 KB、签名约 0.6 MB，30fps 逐帧拷贝等于每秒 18 MB
  // 的内存流量，换来的只是一个语义上等价的基线。
  baseline_.swap(current_);
  baseline_signature_.swap(current_signature_);
  baseline_valid_ = true;
}

void FrameChangeDetector::Reset() noexcept {
  baseline_.clear();
  current_.clear();
  baseline_signature_.clear();
  current_signature_.clear();
  dirty_mask_.clear();
  magnitude_.clear();
  baseline_valid_ = false;
  static_streak_ = 0;
  grid_width_ = 0;
  grid_height_ = 0;
  frame_width_ = 0;
  frame_height_ = 0;
  pending_ = ChangeResult{};
}

}  // namespace media
}  // namespace nycdesk
