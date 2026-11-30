// 文字/边缘检测实现：块内平均梯度 + 亮度标准差 → 连通域剔噪。
//
// 采样步长 2：字形笔画的宽度通常 ≥2px，隔点采样仍然能抓到边缘；而整屏逐像素求梯度在
// 1080p 上是每帧 200 万次运算（≈4ms），放到 30fps 的会话线程里就吃掉一个可观的预算。
// 步长 2 把它降到 50 万次（≈1ms），检测结果与逐像素版本的块级判定几乎一致。

#include "nycdesk/media/text_mask.hpp"

#include <cmath>
#include <utility>
#include <vector>

namespace nycdesk {
namespace media {
namespace {

inline std::uint32_t LumaOf(const std::uint8_t* bgra) noexcept {
  return (77u * bgra[2] + 150u * bgra[1] + 29u * bgra[0]) >> 8;
}

inline std::uint32_t AbsDiff(std::uint32_t a, std::uint32_t b) noexcept {
  return a > b ? a - b : b - a;
}

}  // namespace

double TextMask::coverage() const noexcept {
  if (cells_.empty()) {
    return 0.0;
  }
  std::size_t text_cells = 0;
  for (const std::uint8_t value : cells_) {
    if (value != 0) {
      ++text_cells;
    }
  }
  return static_cast<double>(text_cells) / static_cast<double>(cells_.size());
}

void TextMask::Clear() noexcept {
  cells_.clear();
  regions_.clear();
  cols_ = 0;
  rows_ = 0;
  cell_px_ = 0;
}

void TextMask::SetGrid(std::uint32_t cols, std::uint32_t rows, std::uint32_t cell_px,
                       std::vector<std::uint8_t> cells) {
  cols_ = cols;
  rows_ = rows;
  cell_px_ = cell_px;
  cells_ = std::move(cells);
  regions_.clear();
}

void DetectText(const std::uint8_t* bgra, std::uint32_t width, std::uint32_t height,
                std::uint32_t stride, const TextMaskConfig& config, TextMask* out) noexcept {
  if (out == nullptr) {
    return;
  }
  out->Clear();
  if (bgra == nullptr || width == 0 || height == 0 || stride < width * 4u) {
    return;
  }

  std::uint32_t cell = config.cell_px == 0 ? 8u : config.cell_px;
  const std::uint32_t cols = (width + cell - 1) / cell;
  const std::uint32_t rows = (height + cell - 1) / cell;
  std::vector<std::uint32_t> grad_sum(static_cast<std::size_t>(cols) * rows, 0);
  std::vector<std::uint32_t> luma_sum(static_cast<std::size_t>(cols) * rows, 0);
  std::vector<std::uint64_t> luma_sq_sum(static_cast<std::size_t>(cols) * rows, 0);
  std::vector<std::uint32_t> samples(static_cast<std::size_t>(cols) * rows, 0);

  constexpr std::uint32_t kStep = 2;
  for (std::uint32_t y = 1; y + 1 < height; y += kStep) {
    const std::uint8_t* row = bgra + static_cast<std::size_t>(y) * stride;
    const std::uint8_t* row_up = bgra + static_cast<std::size_t>(y - 1) * stride;
    const std::uint8_t* row_down = bgra + static_cast<std::size_t>(y + 1) * stride;
    const std::uint32_t cy = y / cell;
    for (std::uint32_t x = 1; x + 1 < width; x += kStep) {
      const std::uint32_t luma = LumaOf(row + static_cast<std::size_t>(x) * 4u);
      const std::uint32_t dx = AbsDiff(LumaOf(row + static_cast<std::size_t>(x - 1) * 4u),
                                       LumaOf(row + static_cast<std::size_t>(x + 1) * 4u));
      const std::uint32_t dy = AbsDiff(LumaOf(row_up + static_cast<std::size_t>(x) * 4u),
                                       LumaOf(row_down + static_cast<std::size_t>(x) * 4u));
      const std::size_t index = static_cast<std::size_t>(cy) * cols + (x / cell);
      grad_sum[index] += dx + dy;
      luma_sum[index] += luma;
      luma_sq_sum[index] += static_cast<std::uint64_t>(luma) * luma;
      ++samples[index];
    }
  }

  std::vector<std::uint8_t> text(static_cast<std::size_t>(cols) * rows, 0);
  for (std::size_t index = 0; index < text.size(); ++index) {
    const std::uint32_t count = samples[index];
    if (count == 0) {
      continue;
    }
    const std::uint32_t mean_grad = grad_sum[index] / count;
    if (mean_grad < config.edge_threshold) {
      continue;
    }
    // 块内亮度标准差：stddev = sqrt(E[y²] − E[y]²)。逐块一次 sqrt，块数最多 32k，
    // 代价可以忽略；用浮点是为了让阈值是「灰度级」这个可以直接解释的量。
    const double mean = static_cast<double>(luma_sum[index]) / static_cast<double>(count);
    const double mean_sq = static_cast<double>(luma_sq_sum[index]) / static_cast<double>(count);
    const double variance = mean_sq - mean * mean;
    const double stddev = variance > 0.0 ? std::sqrt(variance) : 0.0;
    if (stddev >= static_cast<double>(config.contrast_threshold)) {
      text[index] = 1;
    }
  }

  // 连通域（8 邻域）：把孤立块当噪声剔掉。8 邻域而不是 4 邻域，是因为斜笔画在块级网格上
  // 只在对角相邻，4 邻域会把一撇一捺拆成两个「孤立块」。
  std::vector<std::uint8_t> visited(text.size(), 0);
  std::vector<std::uint32_t> stack;
  std::vector<std::uint32_t> component;
  std::vector<std::uint8_t> keep(text.size(), 0);
  std::vector<TextRegion> regions;
  const std::uint32_t min_cells = config.min_component_cells == 0 ? 1 : config.min_component_cells;
  for (std::uint32_t cy = 0; cy < rows; ++cy) {
    for (std::uint32_t cx = 0; cx < cols; ++cx) {
      const std::size_t start = static_cast<std::size_t>(cy) * cols + cx;
      if (text[start] == 0 || visited[start] != 0) {
        continue;
      }
      component.clear();
      stack.clear();
      stack.push_back(static_cast<std::uint32_t>(start));
      visited[start] = 1;
      std::uint32_t min_x = cx;
      std::uint32_t max_x = cx;
      std::uint32_t min_y = cy;
      std::uint32_t max_y = cy;
      while (!stack.empty()) {
        const std::uint32_t index = stack.back();
        stack.pop_back();
        component.push_back(index);
        const std::uint32_t px = index % cols;
        const std::uint32_t py = index / cols;
        if (px < min_x) {
          min_x = px;
        }
        if (px > max_x) {
          max_x = px;
        }
        if (py < min_y) {
          min_y = py;
        }
        if (py > max_y) {
          max_y = py;
        }
        for (int dy = -1; dy <= 1; ++dy) {
          for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) {
              continue;
            }
            const int nx = static_cast<int>(px) + dx;
            const int ny = static_cast<int>(py) + dy;
            if (nx < 0 || ny < 0 || nx >= static_cast<int>(cols) || ny >= static_cast<int>(rows)) {
              continue;
            }
            const std::size_t neighbour =
                static_cast<std::size_t>(ny) * cols + static_cast<std::uint32_t>(nx);
            if (text[neighbour] == 0 || visited[neighbour] != 0) {
              continue;
            }
            visited[neighbour] = 1;
            stack.push_back(static_cast<std::uint32_t>(neighbour));
          }
        }
      }
      if (component.size() < min_cells) {
        continue;
      }
      for (const std::uint32_t index : component) {
        keep[index] = 1;
      }
      if (regions.size() < config.max_regions) {
        TextRegion region{};
        region.x = min_x * cell;
        region.y = min_y * cell;
        const std::uint32_t px1 = (max_x + 1u) * cell < width ? (max_x + 1u) * cell : width;
        const std::uint32_t py1 = (max_y + 1u) * cell < height ? (max_y + 1u) * cell : height;
        region.width = px1 - region.x;
        region.height = py1 - region.y;
        region.cells = static_cast<std::uint32_t>(component.size());
        regions.push_back(region);
      }
    }
  }

  out->cols_ = cols;
  out->rows_ = rows;
  out->cell_px_ = cell;
  out->cells_ = std::move(keep);
  out->regions_ = std::move(regions);
}

}  // namespace media
}  // namespace nycdesk
