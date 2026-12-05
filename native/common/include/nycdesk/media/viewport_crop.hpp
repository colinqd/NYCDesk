// 可视区裁剪（schema_rev 22）：把「主控端在看哪一块」变成「从采集帧的哪一块、输出多大」。
//
// 为什么这段数学必须在 common：平台层只该认识 OS 调用（Windows 的 StretchDIBits 子矩形、
// Linux 的 XShm 子矩形），「裁哪一块、输出多大、1:1 还是降分辨率」是会话策略；两个平台的
// 裁剪矩形必须逐像素相同，否则同一次手势在两端落到的桌面位置不同。
//
// 三条硬约束（越界的代价写在这里，调用方不必重复判断）：
//   * 输出宽高必须是**偶数**：H.264 的 4:2:0 色度按 2x2 采样，奇数边长要么被编码器拒绝，
//     要么在右下边缘留一条错色带。裁剪窗口的宽高也一并按偶数对齐 —— 1:1 直出要求
//     out == crop，若 crop 是奇数，输出就只能少一列，画面会横向错半像素。
//   * 裁剪窗口不放大：可视区大于源帧、或输出要求大于裁剪窗口时一律按裁剪窗口走。
//     放大没有信息量，且会让码率按平方上涨（1.5x 面积 = 2.25 倍像素）。
//   * 退化几何（宽高为 0 / 越界 / 小于可编码下限）返回「不裁剪 + 整帧」，理由 Geometry。
//     宁可发一张整帧让主控端自己缩放，也不要发一块 4x2 的碎片 —— 那是"没画面"。
//
// 坐标系：归一化矩形是**采集帧**的坐标（不是虚拟桌面）。采集帧本身就是那块屏的物理像素，
// DPI 缩放已经在帧里体现，所以多显示器与 DPI 都不进入这段数学。

#ifndef NYCDESK_MEDIA_VIEWPORT_CROP_HPP_
#define NYCDESK_MEDIA_VIEWPORT_CROP_HPP_

#include <cstdint>

#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace media {

/** 归一化矩形（Q16 定点：0..65535 表示 0..1）。与 session.viewport 的 wire 值同比。 */
struct NormRectQ16 {
  std::uint16_t left{0};
  std::uint16_t top{0};
  std::uint16_t width{0};
  std::uint16_t height{0};
};

/**
 * 一次裁剪请求。为什么把 9 个参数收成一个结构体：这 7 项是**同一个事实的不同轴**
 * （源帧尺寸、可视区、设备像素、本地缩放、带宽上限），逐项传参时调用方漏一项不会报错 ——
 * 例如忘传 client_scale 就退回「在看全局」，用户放大之后画面永远不裁；而裁剪窗口与输出
 * 尺寸又必须由同一份输入同时算出（1:1 要求 out == crop），拆成两次调用就会自相矛盾。
 */
struct CropRequest {
  /** 采集帧尺寸（像素）。 */
  std::uint32_t src_width{0};
  std::uint32_t src_height{0};
  /** 可视区（采集帧的归一坐标）。 */
  NormRectQ16 rect;
  /** 可视区在主控端设备上的像素尺寸（1:1 的目标）。 */
  std::uint32_t device_px_width{0};
  std::uint32_t device_px_height{0};
  /** 主控端本地缩放倍数（1.0 = 适应窗口）。< 1 表示在看全局 → 不裁剪。 */
  double client_scale{1.0};
  /** 带宽允许的输出宽度上限（0 = 不限）。只影响 out_*，不影响裁剪窗口。 */
  std::uint32_t out_width_cap{0};
};

/** 裁剪计划：源矩形（采集帧像素）+ 输出尺寸（编码像素）。 */
struct CropPlan {
  /** 源矩形左上角（采集帧像素）。 */
  std::uint32_t source_x{0};
  std::uint32_t source_y{0};
  /** 源矩形宽高（采集帧像素，偶数对齐）。 */
  std::uint32_t source_width{0};
  std::uint32_t source_height{0};
  /** 编码输出尺寸（偶数）。 */
  std::uint32_t out_width{0};
  std::uint32_t out_height{0};
  /** 是否真的裁了（false = 整帧）。 */
  bool cropped{false};

  bool operator==(const CropPlan& other) const {
    return source_x == other.source_x && source_y == other.source_y &&
           source_width == other.source_width && source_height == other.source_height &&
           out_width == other.out_width && out_height == other.out_height &&
           cropped == other.cropped;
  }
  bool operator!=(const CropPlan& other) const { return !(*this == other); }
};

/**
 * 算一份裁剪计划。**纯函数**：同样的输入永远给出同样的输出，调用方不必先清任何状态。
 *
 * @param request 一次请求的全部输入（源帧、可视区、设备像素、本地缩放、带宽上限）
 * @param plan    输出；只在返回 true 时被写（未裁剪时也给出一份"整帧"计划）
 * @param reason  输出：Normal / Bandwidth / Geometry（Static 由调用方判定，见下）
 * @return false 只在源帧本身不可用（小于可编码下限）时返回，此时调用方按老路径发整帧。
 *         退化几何返回 true 且 plan 是整帧、reason=Geometry —— 主控端要能收到一份 ack
 *         说"这次没裁成、原因是几何"，否则它会把"没裁成"当成"裁剪生效了"。
 *
 * 不做两件调用方通常想要的事，因为它们是**有状态**的：
 *   * 「与上一份计划相同就跳过」——那是会话层的去抖（见 host_runner 的 viewport 处理）；
 *   * 「尺寸变了要重配编码器」——那是编码器持有者的事实。
 * 纯函数在这里断掉状态，才能在单测里穷举几何。
 */
bool ComputeViewportCrop(const CropRequest& request, CropPlan* plan,
                         protocol::ViewportReason* reason);

/**
 * 从 [previous] 换到 [next] 需要重配编码器吗（= 输出尺寸变了）。
 *
 * 为什么值得单独一个函数：这是「要不要出一颗 IDR」的唯一判据，而它的两个分支代价差了两个
 * 数量级。
 *   * 输出尺寸变了 —— 编码器要按新高宽重配（新的 SPS/PPS），解码器的参考帧与新高宽对不上，
 *     这一颗 IDR 是**必须**的，还要绕过闸门，否则新几何要等到下一个关键帧才可见。
 *   * 只是裁剪窗口平移（缩放倍数不变）—— 编码器与输出尺寸一个字节都没改，解码器把 P 帧
 *     照常解出来即可，**一颗 IDR 都不需要**。这里要 IDR 的代价是：用户每拖一下画面
 *     （mf_software，1920×1080）就多编码一颗大几十 KB 的关键帧，拖动因此一顿一顿。
 *
 * 判据刻意只看 `out_*`：裁剪窗口（source_*）进编码器之前已经被重采样成输出尺寸，
 * 它变不变对编码器是透明的。
 */
bool PlanNeedsReconfigure(const CropPlan& previous, const CropPlan& next);

/**
 * 一块矩形的像素尺寸。单独一个类型只为一件事：把「哪个数是桌面、哪个数是这一帧」
 * 变成签名的一部分，调用点没法把两个同类型的 uint32 位置传反。
 */
struct SourceExtent {
  std::uint32_t width{0};
  std::uint32_t height{0};
};

/**
 * `session.viewport_ack` 的 `source_width/source_height` 要报的尺寸 = **桌面**尺寸。
 *
 * 为什么不能直接报交付帧（[delivered_width]）：GPU 捕获后端（`SetFrameGeometry` 承诺 Ok 的
 * WGC/GDI 路径）交付的已经是**裁剪 + 缩放后**的那一块，它的宽高是 out_*，不是桌面。
 * 拿它当 source，`crop/source` 就恒等于整帧，主控端于是把这一块当成整块桌面去摆放 ——
 * 画面比例与落点一起偏，而 ack 自身完全自洽（source == crop == out），现场没有日志能看出来
 * （2026-12-05 真机 `ack桌面 572×1080 ≠ 618`，NYCD-151）。
 *
 * [capture_source_width]/[capture_source_height] 是采集源（桌面的物理像素）的实测尺寸：
 * 会话层每拿到一张**整帧**就重新量一次，所以它才是"桌面多大"的唯一事实。
 * 还没量到（首帧之前为 0）时退回交付尺寸 —— 那时主控端也还没有帧，谁说了都不算。
 */
SourceExtent AckSourceExtent(std::uint32_t delivered_width, std::uint32_t delivered_height,
                             std::uint32_t capture_source_width,
                             std::uint32_t capture_source_height);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_VIEWPORT_CROP_HPP_
