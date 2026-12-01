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

/** 裁剪计划：源矩形（采集帧像素）+ 输出尺寸（编码像素）。 */
struct CropPlan {
  /** 源矩形左上角（采集帧像素）。 */
  std::uint32_t x{0};
  std::uint32_t y{0};
  /** 源矩形宽高（采集帧像素，偶数对齐）。 */
  std::uint32_t width{0};
  std::uint32_t height{0};
  /** 编码输出尺寸（偶数）。 */
  std::uint32_t out_width{0};
  std::uint32_t out_height{0};
  /** 是否真的裁了（false = 整帧）。 */
  bool cropped{false};

  bool operator==(const CropPlan& other) const {
    return x == other.x && y == other.y && width == other.width && height == other.height &&
           out_width == other.out_width && out_height == other.out_height &&
           cropped == other.cropped;
  }
  bool operator!=(const CropPlan& other) const { return !(*this == other); }
};

/**
 * 算一份裁剪计划。**纯函数**：同样的输入永远给出同样的输出，调用方不必先清任何状态。
 *
 * @param src_width      采集帧宽（像素）
 * @param src_height     采集帧高（像素）
 * @param rect           可视区（采集帧的归一坐标）
 * @param device_px_width  可视区在主控端设备上的像素宽（1:1 的目标）
 * @param device_px_height 同上，高
 * @param client_scale   主控端本地缩放倍数（1.0 = 适应窗口）。< 1 表示在看全局 → 不裁剪
 * @param out_width_cap  带宽允许的输出宽度上限（0 = 不限）。只影响 out_*，不影响裁剪窗口
 * @param plan           输出；只在返回 true 时被写（未裁剪时也给出一份"整帧"计划）
 * @param reason         输出：Normal / Bandwidth / Geometry（Static 由调用方判定，见下）
 * @return false 只在源帧本身不可用（小于可编码下限）时返回，此时调用方按老路径发整帧。
 *         退化几何返回 true 且 plan 是整帧、reason=Geometry —— 主控端要能收到一份 ack
 *         说"这次没裁成、原因是几何"，否则它会把"没裁成"当成"裁剪生效了"。
 *
 * 不做两件调用方通常想要的事，因为它们是**有状态**的：
 *   * 「与上一份计划相同就跳过」——那是会话层的去抖（见 host_runner 的 viewport 处理）；
 *   * 「尺寸变了要重配编码器」——那是编码器持有者的事实。
 * 纯函数在这里断掉状态，才能在单测里穷举几何。
 */
bool ComputeViewportCrop(std::uint32_t src_width, std::uint32_t src_height,
                         const NormRectQ16& rect, std::uint32_t device_px_width,
                         std::uint32_t device_px_height, double client_scale,
                         std::uint32_t out_width_cap, CropPlan* plan,
                         protocol::ViewportReason* reason);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_VIEWPORT_CROP_HPP_
