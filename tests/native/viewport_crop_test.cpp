// 可视区裁剪的几何判据（schema_rev 22）。
//
// 为什么要单独钉住这一份：裁剪矩形算错的代价不是"画面难看"，而是**落点错位** ——
// 主控端按 ack 里的 crop 反算归一坐标，被控端按自己的 crop 裁，两边差一格，用户点的
// 东西就偏一格。所以这里断言的是具体像素，不是"大致在这个范围"。

#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/media/viewport_crop.hpp"

namespace {

using nycdesk::media::ComputeViewportCrop;
using nycdesk::media::CropRequest;
using nycdesk::media::CropPlan;
using nycdesk::media::NormRectQ16;
using nycdesk::protocol::ViewportReason;

// 归一化 ↔ Q16：夹具里用百分比写更接近人话，也避免测试里到处出现 65535 的倍数。
constexpr std::uint16_t Q(double ratio) {
  return static_cast<std::uint16_t>(ratio * 65535.0 + 0.5);
}

NormRectQ16 Rect(double left, double top, double width, double height) {
  NormRectQ16 rect{};
  rect.left = Q(left);
  rect.top = Q(top);
  rect.width = Q(width);
  rect.height = Q(height);
  return rect;
}

}  // namespace

// 4K 桌面上放大 2x：可视区是整帧的 1/2 × 1/2，左上角在 (1/4, 1/4)。
TEST(viewport_crop_2x_lands_on_quarter_rect) {
  CropPlan plan{};
  ViewportReason reason{};
  CHECK(ComputeViewportCrop(CropRequest{3840, 2160, Rect(0.25, 0.25, 0.5, 0.5), 1080, 2.0, 0}, &plan, &reason));
  CHECK_EQ(plan.source_x, 960u);
  CHECK_EQ(plan.source_y, 540u);
  CHECK_EQ(plan.source_width, 1920u);
  CHECK_EQ(plan.source_height, 1080u);
  CHECK(plan.cropped);
  // 可视区 1920 源像素 > 设备 1080 像素：输出按设备像素走（也是 1:1 之外唯一合理的选择）。
  CHECK_EQ(plan.out_width, 1080u);
  CHECK_EQ(plan.out_height, 608u);  // round(1080 * 1080 / 1920) = 607.5 → 608，偶数
  CHECK(reason == ViewportReason::Normal);
}

// 1:1：可视区在设备上正好是 960×540，输出就必须**等于**裁剪窗口（零重采样）。
TEST(viewport_crop_1to1_output_equals_crop) {
  CropPlan plan{};
  ViewportReason reason{};
  CHECK(ComputeViewportCrop(CropRequest{1920, 1080, Rect(0.25, 0.25, 0.5, 0.5), 960, 1.0, 0}, &plan, &reason));
  CHECK_EQ(plan.source_x, 480u);
  CHECK_EQ(plan.source_y, 270u);
  CHECK_EQ(plan.source_width, 960u);
  CHECK_EQ(plan.source_height, 540u);
  CHECK_EQ(plan.out_width, plan.source_width);
  CHECK_EQ(plan.out_height, plan.source_height);
  CHECK(reason == ViewportReason::Normal);
}

// 缩到看全局（scale < 1）：不裁剪，只降分辨率 —— 这是改之前的行为，必须原样保留。
TEST(viewport_crop_zoom_out_keeps_full_frame) {
  CropPlan plan{};
  ViewportReason reason{};
  CHECK(ComputeViewportCrop(CropRequest{1920, 1080, Rect(0.0, 0.0, 1.0, 1.0), 1080, 0.5, 0}, &plan, &reason));
  CHECK(!plan.cropped);
  CHECK_EQ(plan.source_x, 0u);
  CHECK_EQ(plan.source_width, 1920u);
  CHECK_EQ(plan.out_width, 1920u);
  CHECK(reason == ViewportReason::Normal);
}

// 带宽不足：裁剪窗口不变，只降输出分辨率，理由必须是 Bandwidth（主控端据此决定
// "等带宽"还是"换手势"，两种处置完全不同）。
TEST(viewport_crop_bandwidth_lowers_output_only) {
  CropPlan plan{};
  ViewportReason reason{};
  CHECK(ComputeViewportCrop(CropRequest{1920, 1080, Rect(0.25, 0.25, 0.5, 0.5), 960, 1.0, 640}, &plan, &reason));
  CHECK_EQ(plan.source_width, 960u);
  CHECK_EQ(plan.source_height, 540u);
  CHECK_EQ(plan.out_width, 640u);
  CHECK_EQ(plan.out_height, 360u);
  CHECK(reason == ViewportReason::Bandwidth);
}

// 退化几何：宽度为 0 的帧（老客户端只发了一个框、没带比例）一律整帧 + Geometry。
TEST(viewport_crop_degenerate_rect_falls_back_to_full_frame) {
  CropPlan plan{};
  ViewportReason reason{};
  CHECK(ComputeViewportCrop(CropRequest{1920, 1080, Rect(0.1, 0.1, 0.0, 0.5), 1080, 2.0, 0}, &plan, &reason));
  CHECK(!plan.cropped);
  CHECK_EQ(plan.source_x, 0u);
  CHECK_EQ(plan.source_y, 0u);
  CHECK_EQ(plan.source_width, 1920u);
  CHECK_EQ(plan.source_height, 1080u);
  CHECK(reason == ViewportReason::Geometry);

  // 起点越界同样退化：不裁、报几何。
  CHECK(ComputeViewportCrop(CropRequest{1920, 1080, Rect(1.0, 1.0, 0.5, 0.5), 1080, 2.0, 0}, &plan, &reason));
  CHECK(!plan.cropped);
  CHECK(reason == ViewportReason::Geometry);
}

// 贴右下角：归一矩形允许 x+w 略微超过 1，裁剪窗口必须被拉回帧内，仍然偶数对齐。
TEST(viewport_crop_clamps_to_frame_edge) {
  CropPlan plan{};
  ViewportReason reason{};
  CHECK(ComputeViewportCrop(CropRequest{1920, 1080, Rect(0.75, 0.75, 0.5, 0.5), 960, 2.0, 0}, &plan, &reason));
  CHECK_EQ(plan.source_width, 960u);
  CHECK_EQ(plan.source_height, 540u);
  CHECK_EQ(plan.source_x, 960u);
  CHECK_EQ(plan.source_y, 540u);
  CHECK(plan.source_x + plan.source_width == 1920u);
  CHECK(plan.source_y + plan.source_height == 1080u);
  CHECK(reason == ViewportReason::Normal);
}

// 视口覆盖整帧（scale=1 的适应窗口）：裁与不裁是同一块，按不裁处理，避免 1:1 判定
// 在"整帧"与"整帧少一列"之间来回抖。
TEST(viewport_crop_full_frame_is_not_cropped) {
  CropPlan plan{};
  ViewportReason reason{};
  CHECK(ComputeViewportCrop(CropRequest{1920, 1080, Rect(0.0, 0.0, 1.0, 1.0), 1920, 1.0, 0}, &plan, &reason));
  CHECK(!plan.cropped);
  CHECK_EQ(plan.out_width, 1920u);
  CHECK_EQ(plan.out_height, 1080u);
}

// 源帧不可用（比可编码下限还窄）= 调用方按老路径走，本函数不产出计划。
TEST(viewport_crop_rejects_unusable_source) {
  CropPlan plan{};
  ViewportReason reason{};
  CHECK(!ComputeViewportCrop(CropRequest{8, 8, Rect(0.0, 0.0, 1.0, 1.0), 8, 1.0, 0}, &plan, &reason));
  CHECK(!ComputeViewportCrop(CropRequest{1920, 1080, Rect(0.0, 0.0, 1.0, 1.0), 960, 1.0, 0}, nullptr, &reason));
}

// 同一份输入必须给出同一份计划（会话层靠它判 "Static"，即"跟上一份一样就不重配"）。
TEST(viewport_crop_is_deterministic) {
  CropPlan first{};
  CropPlan second{};
  ViewportReason reason_a{};
  ViewportReason reason_b{};
  const NormRectQ16 rect = Rect(0.3333, 0.1111, 0.3333, 0.3333);
  CHECK(ComputeViewportCrop(CropRequest{2560, 1440, rect, 800, 1.7, 1280}, &first, &reason_a));
  CHECK(ComputeViewportCrop(CropRequest{2560, 1440, rect, 800, 1.7, 1280}, &second, &reason_b));
  CHECK(first == second);
  CHECK(reason_a == reason_b);
}

// 放大态整帧同样受带宽上限约束（NYCD-506）：主控端从 NYCD-312 起永远上报整块桌面
// （rect=0,0,1,1），放大看细节在宿主这里走的就是整帧分支；此时 out_width_cap 是自适应
// 目标宽度（整块桌面在该密度下的上限），不是可视区像素数。旧实现在 client_scale > 1
// 时把上限清零，导致自适应降分辨率（1920→1580/1280/960）永远不落地，编码器停在
// 1920×1080、码率地板按 1580 档算成 1700 kbps → 大帧被预算拒发 1 秒（video_stall）。
TEST(viewport_crop_zoomed_in_full_frame_respects_bandwidth_cap) {
  CropPlan plan{};
  ViewportReason reason{};
  // 现场那一组：1920×1080、放大 1.26x、整帧上报、自适应目标宽度 1580。
  CHECK(ComputeViewportCrop(CropRequest{1920, 1080, Rect(0.0, 0.0, 1.0, 1.0), 1580, 1.26, 1580},
                            &plan, &reason));
  CHECK(!plan.cropped);
  CHECK_EQ(plan.source_width, 1920u);
  CHECK_EQ(plan.out_width, 1580u);
  CHECK_EQ(plan.out_height, 888u);  // round(1080 * 1580 / 1920) = 888.75 → 偶数对齐 888
  CHECK(reason == ViewportReason::Bandwidth);

  // 几何退化（rect 为 0）仍报 Geometry，但带宽上限照样生效（不再因放大而无视）。
  CHECK(ComputeViewportCrop(CropRequest{3840, 2160, Rect(0.0, 0.0, 0.0, 0.0), 1920, 2.4, 1920},
                            &plan, &reason));
  CHECK(!plan.cropped);
  CHECK_EQ(plan.out_width, 1920u);
  CHECK(reason == ViewportReason::Geometry);

  // 上限不小于源宽：不缩放、reason=Normal（不许放大）。
  CHECK(ComputeViewportCrop(CropRequest{1920, 1080, Rect(0.0, 0.0, 1.0, 1.0), 1920, 2.4, 1920},
                            &plan, &reason));
  CHECK_EQ(plan.out_width, 1920u);
  CHECK_EQ(plan.out_height, 1080u);
  CHECK(reason == ViewportReason::Normal);

  // 缩小态（<=1）仍然按上限压：那时整块桌面都在可视区里，多发是纯浪费。
  CHECK(ComputeViewportCrop(CropRequest{3840, 2160, Rect(0.0, 0.0, 1.0, 1.0), 800, 0.5, 800}, &plan, &reason));
  CHECK_EQ(plan.out_width, 800u);
  CHECK(reason == ViewportReason::Bandwidth);
}

// 平移（缩放倍数不变）**不许**触发编码器重配：输出尺寸不变 = 解码器参考帧仍然有效，
// 这个判据是「拖动时要不要出一颗 IDR」的唯一依据。改判据的代价是每拖一下一颗 1080p IDR。
TEST(viewport_crop_pan_keeps_output_size_so_no_reconfigure) {
  // 同一倍数（1.7）、同一可视区尺寸（800×450 设备像素）下横移：窗口变了，输出尺寸不变。
  CropPlan before{};
  CropPlan after{};
  ViewportReason reason{};
  CHECK(ComputeViewportCrop(CropRequest{1920, 1080, Rect(0.2500, 0.0000, 0.5000, 1.0), 800, 2.0, 0},
                            &before, &reason));
  CHECK(ComputeViewportCrop(CropRequest{1920, 1080, Rect(0.3125, 0.0000, 0.5000, 1.0), 800, 2.0, 0},
                            &after, &reason));
  CHECK(before != after);  // 窗口确实平移了
  CHECK_EQ(before.out_width, after.out_width);
  CHECK_EQ(before.out_height, after.out_height);
  CHECK(!nycdesk::media::PlanNeedsReconfigure(before, after));

  // 放大倍数变了 → 可视区变小 → 输出尺寸换 → 必须重配（并因此必须有一颗 IDR）。
  CropPlan zoomed{};
  CHECK(ComputeViewportCrop(CropRequest{1920, 1080, Rect(0.1667, 0.0000, 0.3333, 1.0), 800, 3.0, 0},
                            &zoomed, &reason));
  CHECK_EQ(zoomed.out_width, 640u);
  CHECK(nycdesk::media::PlanNeedsReconfigure(before, zoomed));
}

// ack 的 source_* 报的是**桌面**，不是这一拍交付的那一块（2026-12-05，NYCD-151）。
//
// 现场：GPU 捕获后端交付的已经是裁剪+缩放后的帧（572×1080），会话层把交付尺寸当成桌面
// 上报，于是 crop/source 恒等于整帧 —— 主控端把这一块当成整块桌面摆放，画面比例与落点
// 一起偏，而 ack 自身完全自洽（`整帧 572×1080 → 572×1080` 与 `ack桌面 572×1080 ≠ 618`
// 出现在同一行读数里）。
TEST(viewport_crop_ack_source_is_desktop_not_delivered_crop) {
  // 桌面 879 × 1080 的一屏，裁出来交付的是 572×1080（现场那一组比例）。
  nycdesk::media::SourceExtent extent =
      nycdesk::media::AckSourceExtent(572, 1080, 879, 1080);
  CHECK_EQ(extent.width, 879u);
  CHECK_EQ(extent.height, 1080u);

  // 首帧之前量不到源几何：只能报交付尺寸（那一刻主控端手里也没有帧，谁说了都不算）。
  extent = nycdesk::media::AckSourceExtent(572, 1080, 0, 0);
  CHECK_EQ(extent.width, 572u);
  CHECK_EQ(extent.height, 1080u);

  // 只量到一维（源几何半残）也退回：source 的宽高来自两个时代比报错更贵。
  extent = nycdesk::media::AckSourceExtent(572, 1080, 879, 0);
  CHECK_EQ(extent.width, 572u);
  CHECK_EQ(extent.height, 1080u);
}
