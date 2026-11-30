#include "nycdesk/media/frame_scale.hpp"

#include <cmath>

namespace nycdesk {
namespace media {
namespace {

// 偶数对齐是 H.264 硬要求（4:2:0 的色度按 2x2 采样），所以"算出来的尺寸"与
// "能编码的尺寸"之间必须过这一道；下限在同一个地方夹，免得两个调用点各夹一次。
std::uint32_t EncodableDimension(std::uint32_t value) {
  const std::uint32_t even = value & ~1u;
  return even < kMinScaleDimension ? kMinScaleDimension : even;
}

}  // namespace

bool ComputeScaledSize(std::uint32_t width, std::uint32_t height, const ScaleRequest& request,
                       std::uint32_t* out_width, std::uint32_t* out_height) {
  if (out_width == nullptr || out_height == nullptr || width == 0 || height == 0) {
    return false;
  }
  if (!request.requested()) {
    return false;
  }

  std::uint32_t target_width = 0;
  if (request.max_width > 0) {
    target_width = request.max_width < width ? request.max_width : width;
  } else {
    // 解析层已经把倍率卡在 [0.25, 1.0]，这里再夹一次：这个函数是纯数学，
    // 不该因为某个调用方（测试 / 未来的 FFI 入口）绕过 CLI 就把 0 宽递给编码器。
    const double factor = request.factor < kMinScaleFactor
                              ? kMinScaleFactor
                              : (request.factor > kMaxScaleFactor ? kMaxScaleFactor : request.factor);
    target_width = static_cast<std::uint32_t>(std::lround(static_cast<double>(width) * factor));
  }
  target_width = EncodableDimension(target_width);
  if (target_width >= width) {
    return false;   // 不小于源：放大没有场景，且会让码率更高
  }

  const double scaled_height = static_cast<double>(height) * static_cast<double>(target_width) /
                               static_cast<double>(width);
  // 高度按**最终宽度**重算，不按倍率：宽度偶数对齐之后两者已经有偏差，按倍率算会出现
  // 一像素级的比例误差，长期表现为画面轻微纵向拉伸。
  const std::uint32_t target_height =
      static_cast<std::uint32_t>(std::lround(scaled_height)) & ~1u;
  if (target_height < kMinScaleDimension || target_height > height) {
    // 极端几何（例如 4000x20 的长条）缩完高度只剩几像素：这不是降规格，是没画面。
    // 宁可保持原尺寸并让上层如实报"未缩"。
    return false;
  }

  *out_width = target_width;
  *out_height = target_height;
  return true;
}

}  // namespace media
}  // namespace nycdesk
