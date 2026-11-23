// 黑帧检测实现。所有除法都先保证分母非零（total >= 1），所有指针运算都先过尺寸校验。

#include "nycdesk/common/black_frame.hpp"

#include <algorithm>
#include <cmath>

namespace nycdesk {
namespace {

constexpr std::uint32_t kBytesPerPixelRgb = 4;

// 采样点数硬上限（安全阀，不是画质档位）。真实分辨率不变量只要这么多点：
//   1080p ~3.0 万、4K ~5.7 万、8K(7680×4320) ~11.1 万、16K ~22.2 万 —— 都在 1 Mi 之下。
// 触到它的条件是 `min_rows × per_row > 1 Mi`（不变量优先时的预算反推值超上限），量级远高于 1e-4：
//   1920×1080 / 2560×1440：永不触发（height×per_row = 297,000 / 527,040 < 1 Mi，哪怕 ratio→0）
//   3840×2160：ratio < 4/height = 0.185%      （row_step 固定到 1，2160×549 = 1,185,840）
//   7680×4320：ratio < 0.232%
//   15360×8640：ratio < 0.440%
// 也就是只有把判据配到「千分之二」这种病态小值才会碰到。触到之后是**单调退让**：预算封顶 1 Mi，
// row_step 变大、不变量被打破（这正是安全阀的用途 —— 宁可漏检也不让单帧 Inspect 烧掉几十毫秒）。
constexpr std::uint32_t kMaxSampleBudget = 1u << 20;  // 1 048 576 点/帧

// BT.601 近似亮度（整数运算，避免每像素浮点）。
int LumaFromRgb(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept {
  return (77 * static_cast<int>(r) + 150 * static_cast<int>(g) + 29 * static_cast<int>(b)) >> 8;
}

// 一行需要多少字节（不含 stride 的尾部 padding）。
std::size_t RowBytes(std::uint16_t width, PixelFmt format) noexcept {
  switch (format) {
    case PixelFmt::BGRA8:
    case PixelFmt::RGBA8:
      return static_cast<std::size_t>(width) * kBytesPerPixelRgb;
    case PixelFmt::NV12:
      return static_cast<std::size_t>(width);
  }
  return 0;
}

// 取一个采样点的 luma。
int SampleLuma(const std::uint8_t* row, std::uint32_t x, PixelFmt format) noexcept {
  switch (format) {
    case PixelFmt::BGRA8: {
      const std::uint8_t* pixel = row + static_cast<std::size_t>(x) * kBytesPerPixelRgb;
      return LumaFromRgb(pixel[2], pixel[1], pixel[0]);  // B,G,R,A → r=2,g=1,b=0
    }
    case PixelFmt::RGBA8: {
      const std::uint8_t* pixel = row + static_cast<std::size_t>(x) * kBytesPerPixelRgb;
      return LumaFromRgb(pixel[0], pixel[1], pixel[2]);  // R,G,B,A
    }
    case PixelFmt::NV12:
      return static_cast<int>(row[x]);  // 只读 Y 平面，UV 一律不看
  }
  return 0;
}

}  // namespace

const char* FrameVerdictName(FrameVerdict verdict) noexcept {
  switch (verdict) {
    case FrameVerdict::Content:
      return "Content";
    case FrameVerdict::UniformBlack:
      return "UniformBlack";
    case FrameVerdict::NoData:
      return "NoData";
    case FrameVerdict::BlankSurface:
      return "BlankSurface";
  }
  return "Unknown";
}

BlackFrameDetector::BlackFrameDetector(BlackFrameConfig config) : config_(config), stats_() {}

void BlackFrameDetector::Reset() noexcept { stats_ = BlackFrameStats{}; }

FrameVerdict BlackFrameDetector::Inspect(ByteSpan buffer, std::uint16_t width, std::uint16_t height,
                                         std::uint32_t stride, PixelFmt format) {
  // 1) 完全没数据 → NoData（缓冲层问题，不是「屏幕黑」）。
  if (buffer.data == nullptr || buffer.size == 0) {
    return FrameVerdict::NoData;
  }

  // 2) surface 描述为空：捕获对象没建起来 → BlankSurface。
  if (width == 0 || height == 0) {
    return FrameVerdict::BlankSurface;
  }

  // 3) 行宽未知（非法 PixelFmt）或 stride 装不下一行 → NoData（缓冲不合法）。
  const std::size_t row_bytes = RowBytes(width, format);
  if (row_bytes == 0 || static_cast<std::size_t>(stride) < row_bytes) {
    return FrameVerdict::NoData;
  }

  // 4) 缓冲装不下 height 行（最后一行只需 row_bytes，不含尾部 padding）→ NoData。
  //    QA F6 的复现就是「比期望少 1 字节」必须判 NoData，而不是被当成黑屏去降级。
  const std::size_t needed = static_cast<std::size_t>(stride) * static_cast<std::size_t>(height - 1) + row_bytes;
  if (buffer.size < needed) {
    return FrameVerdict::NoData;
  }

  // 5) 双素数 + 逐行相位的去相关采样（详见头文件「采样」「预算下限由判据分辨率反推」两节）。
  const std::uint32_t step = config_.sample_stride_px == 0 ? 1u : config_.sample_stride_px;
  const std::uint32_t step_alt = config_.sample_stride_alt == 0 ? step : config_.sample_stride_alt;
  const std::uint32_t phase_stride = config_.sample_phase_stride == 0 ? 1u : config_.sample_phase_stride;
  const std::uint32_t base_budget = config_.sample_budget == 0 ? 1u : config_.sample_budget;
  const std::uint32_t width_px = static_cast<std::uint32_t>(width);
  const std::uint32_t height_px = static_cast<std::uint32_t>(height);

  // 5a) 每行最多采多少个点：ceil(width / min(主步长, 交替步长))，宁多勿少。
  //
  // 历史缺陷（Stage C 修的那条）：旧实现把预算直接花在「从第 0 行开始、y += x_step」上，
  // 1920×1080 时每行约 274 点，4096 的预算只够走 14 行、最远到 y=1014 —— 只覆盖最上面
  // 15%，「上半屏正常、下半屏黑掉」被判成有内容，黑屏回退永远不触发（方向性错误）。
  const std::uint32_t min_step = std::min(step, step_alt);
  const std::uint32_t per_row = std::max(1u, (width_px + min_step - 1) / min_step);

  // 5b) 不变量：纵向粒度必须**显著细于**判据，否则判据在自己的分辨率以下失效。
  //
  //   row_step <= max(1, floor(height * min_non_black_ratio / 2))
  //
  // 2 倍余量的含义：一条高度恰为判据阈值（默认 2%）的白带至少要压到 2 个采样行，
  // 而不是恰好落在两个采样行之间（那样会「一条 2% 白带测出 0」，把可恢复的虚假降级
  // 判成真黑屏）。实测：旧 4096 默认下 1920×1080 底部 4% 白带 ratio=0.0000，
  // 3840×2160 底部 4% 白带同样 ratio=0.0000 —— 不是精度问题，是判据测不出来。
  const double limit_f =
      static_cast<double>(height_px) * static_cast<double>(config_.min_non_black_ratio) / 2.0;
  const std::uint32_t row_step_limit = limit_f >= 1.0 ? static_cast<std::uint32_t>(limit_f) : 1u;
  const std::uint32_t min_rows = std::max(1u, (height_px + row_step_limit - 1) / row_step_limit);

  // 5c) **预算下限由判据分辨率反推**：不变量优先于基准预算。
  //
  // `sample_budget` 是「按 1080p 档位给的基准预算」（默认 32768），不是硬天花板：
  //   * 1080p(1920×1080)：per_row=275，不变量要 108 行 → 29700 ≤ 32768，基准预算就够；
  //   * 4K(3840×2160)：  per_row=549，不变量要 103 行 → 56547 > 32768，预算必须被顶上去
  //     （固定 32768 只能给 59 行 → row_step=37 → 纵向 1.71%，违反不变量应 ≤21）。
  // 所以「32768」只是 1080p 的档位，实现按分辨率动态算，绝不写死。
  // 上限 kMaxSampleBudget 是成本安全阀，触到它只可能是判据被配到病态小值（见常量注释）。
  const std::uint64_t invariant_points =
      static_cast<std::uint64_t>(min_rows) * static_cast<std::uint64_t>(per_row);
  const std::uint64_t requested =
      std::max<std::uint64_t>(static_cast<std::uint64_t>(base_budget), invariant_points);
  const std::uint32_t sample_budget = static_cast<std::uint32_t>(
      std::min<std::uint64_t>(requested, static_cast<std::uint64_t>(kMaxSampleBudget)));

  // 行预算由最终预算反算，再把行均匀铺满 height。
  // ceil(height / rows_budget)：保证 rows_budget 个采样行能铺到 >= height。
  const std::uint32_t rows_budget = std::max(1u, sample_budget / per_row);
  const std::uint32_t row_step = std::max(1u, (height_px + rows_budget - 1) / rows_budget);

  std::uint64_t total = 0;
  std::uint64_t black = 0;
  double sum = 0.0;
  double sum_sq = 0.0;

  std::uint32_t y = 0;
  std::uint32_t row = 0;
  while (y < height && total < sample_budget) {
    const std::uint8_t* row_ptr = buffer.data + static_cast<std::size_t>(y) * stride;
    // 奇偶行交换步长：只在水平方向换步长不够，7px 的**横**条纹在垂直方向照样共振。
    const std::uint32_t x_step = (row % 2 == 0) ? step : step_alt;
    const std::uint32_t phase = (row * phase_stride) % x_step;
    // 行内也用 per_row 封顶：否则第一行（步长小、相位 0）会把预算吃光，
    // 后面几十行的相位扰动就白设计了。
    std::uint32_t row_samples = 0;
    for (std::uint32_t x = phase; x < width && row_samples < per_row && total < sample_budget; x += x_step) {
      const int luma = SampleLuma(row_ptr, x, format);
      ++total;
      ++row_samples;
      if (luma <= static_cast<int>(config_.luma_black)) {
        ++black;
      }
      sum += static_cast<double>(luma);
      sum_sq += static_cast<double>(luma) * static_cast<double>(luma);
    }
    y += row_step;
    ++row;
  }

  if (total == 0) {
    return FrameVerdict::NoData;  // 理论上不可达（宽高已校验），防御性保留
  }

  const double count = static_cast<double>(total);
  const double mean = sum / count;
  const double variance = std::max(0.0, sum_sq / count - mean * mean);
  const double stddev = std::sqrt(variance);
  const double non_black_ratio = static_cast<double>(total - black) / count;

  stats_.inspected += total;
  stats_.black += black;
  stats_.last_non_black_ratio = static_cast<float>(non_black_ratio);
  stats_.last_luma_mean = static_cast<float>(mean);

  // 6) 几乎全黑 → 黑屏。全零像素同样走这条分支（0 是合法像素值，不是「没数据」）。
  if (non_black_ratio <= static_cast<double>(config_.min_non_black_ratio)) {
    return FrameVerdict::UniformBlack;
  }

  // 7) 灰度极低且平坦 → 黑屏（覆盖「偏亮的纯黑压缩噪声」场景）。
  //    注意这里带 mean 上限：纯白画面 stddev 也是 0，但 mean=255，必须落到 Content。
  const double black_mean_limit = static_cast<double>(config_.luma_black) * 2.0;
  if (stddev < static_cast<double>(config_.min_luma_stddev) && mean <= black_mean_limit) {
    return FrameVerdict::UniformBlack;
  }

  return FrameVerdict::Content;
}

}  // namespace nycdesk
