#include "nycdesk/media/viewport_crop.hpp"

#include <cmath>

#include "nycdesk/media/frame_scale.hpp"

namespace nycdesk {
namespace media {
namespace {

// Q16（0..65535 表示 0..1）→ 像素。四舍五入而不是截断：截断在每一轴上都会系统性偏小
// 半像素，2x 放大时表现为"点右边那一列总是差一点"。
std::uint32_t Q16ToPixels(std::uint32_t q16, std::uint32_t extent) {
  const std::uint64_t scaled = static_cast<std::uint64_t>(q16) * extent + 32767u;
  return static_cast<std::uint32_t>(scaled / 65535u);
}

// 偶数对齐，且不小于可编码下限。floor 而不是 round：向上取整会让裁剪窗口多出一像素
// 不属于可视区的内容，那在 1:1 下是一列错的像素；向下取整只丢最外一像素，且下面的
// x 重定位会把它补回可视区之内。
std::uint32_t EvenFloor(std::uint32_t value) { return value & ~1u; }

std::uint32_t ClampDimension(std::uint32_t value, std::uint32_t limit) {
  if (value > limit) {
    return limit;
  }
  return value < kMinScaleDimension ? kMinScaleDimension : value;
}

// 整帧（不裁剪）的输出尺寸：只按带宽上限等比缩小，不放大。
//
// 上限只在**缩小态**（client_scale <= 1）生效：那时整块桌面都塞在可视区里，按可视区的
// 像素数发就够了，多发纯属浪费带宽。放大态（>1）落进整帧分支只可能是几何退化 —— 用户
// 正盯着细节看，这时把整帧压到可视区像素数等于让文字从 2x 上采样变成 4.8x 上采样，
// 比改之前还糊。宁可多发像素（带宽由自适应管），也不要在放大时替用户降清晰度。
void FillFullFrame(std::uint32_t src_width, std::uint32_t src_height, std::uint32_t out_width_cap,
                   double client_scale, CropPlan* plan, protocol::ViewportReason* reason) {
  plan->source_x = 0;
  plan->source_y = 0;
  plan->source_width = src_width;
  plan->source_height = src_height;
  plan->cropped = false;
  std::uint32_t out_width = EvenFloor(src_width);
  *reason = protocol::ViewportReason::Normal;
  if (client_scale > 1.0) {
    out_width_cap = 0;
  }
  if (out_width_cap > 0 && EvenFloor(out_width_cap) < out_width) {
    out_width = EvenFloor(out_width_cap);
    *reason = protocol::ViewportReason::Bandwidth;
  }
  if (out_width < kMinScaleDimension) {
    out_width = kMinScaleDimension;
  }
  std::uint32_t out_height =
      src_width == 0 ? src_height : static_cast<std::uint32_t>(std::llround(
                                          static_cast<double>(src_height) *
                                          static_cast<double>(out_width) /
                                          static_cast<double>(src_width)));
  out_height = EvenFloor(out_height);
  if (out_height > src_height) {
    out_height = EvenFloor(src_height);
  }
  plan->out_width = out_width;
  plan->out_height = ClampDimension(out_height, src_height);
}

}  // namespace

bool ComputeViewportCrop(const CropRequest& request, CropPlan* plan,
                         protocol::ViewportReason* reason) {
  const std::uint32_t src_width = request.src_width;
  const std::uint32_t src_height = request.src_height;
  const NormRectQ16 rect = request.rect;
  const std::uint32_t device_px_width = request.device_px_width;
  const std::uint32_t device_px_height = request.device_px_height;
  const double client_scale = request.client_scale;
  const std::uint32_t out_width_cap = request.out_width_cap;
  if (plan == nullptr || reason == nullptr || src_width < kMinScaleDimension ||
      src_height < kMinScaleDimension) {
    return false;
  }

  // 缩放倍数 < 1（或没报）= 用户在看全局：整帧降分辨率，不裁剪。这是改之前的行为，
  // 必须逐字节保留 —— 缩小状态下裁剪只会把画面裁掉一块，用户看不到自己点的东西。
  if (!(client_scale >= 1.0)) {
    FillFullFrame(src_width, src_height, out_width_cap, client_scale, plan, reason);
    return true;
  }

  const std::uint32_t want_w = Q16ToPixels(rect.width, src_width);
  const std::uint32_t want_h = Q16ToPixels(rect.height, src_height);
  const std::uint32_t want_x = Q16ToPixels(rect.left, src_width);
  const std::uint32_t want_y = Q16ToPixels(rect.top, src_height);

  // 退化：宽度或高度为 0（协议里 0 不是合法的可视区，只是"没量到"）、或起点已经越界。
  if (want_w == 0 || want_h == 0 || want_x >= src_width || want_y >= src_height) {
    FillFullFrame(src_width, src_height, out_width_cap, client_scale, plan, reason);
    *reason = protocol::ViewportReason::Geometry;
    return true;
  }

  std::uint32_t width = EvenFloor(want_w);
  std::uint32_t height = EvenFloor(want_h);
  if (width < kMinScaleDimension || height < kMinScaleDimension) {
    FillFullFrame(src_width, src_height, out_width_cap, client_scale, plan, reason);
    *reason = protocol::ViewportReason::Geometry;
    return true;
  }
  // 越界（归一矩形允许 x+w 略微超过 1）：从右边沿反推，保住宽度的偶数对齐。
  if (width > src_width) {
    width = EvenFloor(src_width);
  }
  if (height > src_height) {
    height = EvenFloor(src_height);
  }
  const std::uint32_t x = want_x + width > src_width ? src_width - width : want_x;
  const std::uint32_t y = want_y + height > src_height ? src_height - height : want_y;

  // 可视区几乎就是整帧（允许 1 像素的偶数对齐误差）：裁与不裁是同一块，按不裁处理，
  // 免得 1:1 判定在"整帧"与"整帧少一列"之间来回抖。
  if (x == 0 && y == 0 && width + 1 >= src_width && height + 1 >= src_height) {
    FillFullFrame(src_width, src_height, out_width_cap, client_scale, plan, reason);
    return true;
  }

  plan->source_x = x;
  plan->source_y = y;
  plan->source_width = width;
  plan->source_height = height;
  plan->cropped = true;

  // 输出尺寸：可视区在设备上的像素数（1:1 的目标），但绝不放大到裁剪窗口之外。
  *reason = protocol::ViewportReason::Normal;
  std::uint32_t out_width = device_px_width > 0 ? device_px_width : width;
  if (out_width >= width) {
    out_width = width;
  } else {
    out_width = EvenFloor(out_width);
    if (out_width < kMinScaleDimension) {
      out_width = kMinScaleDimension;
    }
  }
  // 带宽不足只降输出分辨率，裁剪窗口**不动**：窗口一动，主控端看到的区域就跳了，
  // 而带宽抖动是每秒都在发生的事。
  if (out_width_cap > 0 && EvenFloor(out_width_cap) < out_width) {
    out_width = EvenFloor(out_width_cap);
    if (out_width < kMinScaleDimension) {
      out_width = kMinScaleDimension;
    }
    *reason = protocol::ViewportReason::Bandwidth;
  }
  std::uint32_t out_height = static_cast<std::uint32_t>(
      std::llround(static_cast<double>(height) * static_cast<double>(out_width) /
                   static_cast<double>(width)));
  out_height = EvenFloor(out_height);
  if (out_height > height) {
    out_height = height;
  }
  // device_px_height 只是交叉印证（主控端的宽高比可能被它的可视区裁掉一点），
  // 真正决定纵向的是"按宽度等比"。两者差得多说明对端算错了，但那不该让画面变形。
  (void)device_px_height;
  plan->out_width = out_width;
  plan->out_height = ClampDimension(out_height, height);
  return true;
}

bool PlanNeedsReconfigure(const CropPlan& previous, const CropPlan& next) {
  return previous.out_width != next.out_width || previous.out_height != next.out_height;
}

SourceExtent AckSourceExtent(std::uint32_t delivered_width, std::uint32_t delivered_height,
                             std::uint32_t capture_source_width,
                             std::uint32_t capture_source_height) {
  SourceExtent extent{};
  // 「桌面多大」只有采集源知道。交付帧的尺寸是"这一拍发出去的那一块"，裁剪之后它比桌面小 ——
  // 拿它当 source 会让 connectivity 收到 source == crop，于是把这**一块**当成整块桌面：
  // 画面按错的比例铺满渲染区、落点整体偏，而 ack 自己看着完全自洽（source == crop == out），
  // 现场只能从「帧宽与被声明的桌面宽不等」才反推得到（2026-12-05 真机 572×1080 ≠ 618）。
  if (capture_source_width > 0 && capture_source_height > 0) {
    extent.width = capture_source_width;
    extent.height = capture_source_height;
    return extent;
  }
  // 还没量到源几何（首帧之前）：只能报交付尺寸，主控端会在帧尺寸已知之后以帧为准。
  extent.width = delivered_width;
  extent.height = delivered_height;
  return extent;
}

}  // namespace media
}  // namespace nycdesk
