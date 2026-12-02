// 降规格的 Linux 实现：CPU 上把 BGRA8 的 region 采样成目标尺寸。
//
// 为什么 Linux 需要一个 CPU 版本（2026-12-02，NYCD-79 之后的缺口）：Windows 侧把这一步
// 交给 GDI `StretchDIBits`（HALFTONE），而 X11 没有等价的"拷一块矩形并重采样"的调用 ——
// XShm 只负责把屏幕像素搬到内存，缩放要自己做。缺了这一层，`FrameScaler` 在 Linux 上是
// nullptr，于是**整条降规格与可视区裁剪在 Linux 宿主上都不生效**：宿主照样算出 `out=960x540`
// 并回了 ack，实际发的还是整帧 1920x1080。那不只是"少个功能"，是 ack 在撒谎。
//
// 两条硬约束与接口注释同源，这里只重复结论：
//   * 输出尺寸 == source region 尺寸时**逐像素拷贝**，不做任何滤波。1:1 模式下主控端要拿
//     解回来的帧与源桌面逐像素比对，任何一次重采样都会让 SSIM 掉到 0.98 以下 ——
//     而 1:1 命中率的判据正是"走的裁剪直出、不是缩放"。
//   * 参数非法一律返回错误，不静默返回原图（那会让"缩了其实没缩"变成看不见的事实）。
//
// 采样方式：双线性（16.16 定点）。缩小时它等价于带权的两点平均，1080p→960 这种一档降
// 采样下与 GDI 的 HALFTONE 在肉眼与 SSIM 上同为"没有明显块状"；纯最近邻会把文字打断。

#ifndef NYCDESK_LINUX_MEDIA_FRAME_SCALER_CPU_HPP_
#define NYCDESK_LINUX_MEDIA_FRAME_SCALER_CPU_HPP_

#include <cstdint>
#include <vector>

#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace media {

class CpuFrameScaler final : public FrameScaler {
 public:
  CpuFrameScaler() = default;
  CpuFrameScaler(const CpuFrameScaler&) = delete;
  CpuFrameScaler& operator=(const CpuFrameScaler&) = delete;
  ~CpuFrameScaler() override;

  Status Scale(const std::uint8_t* src, std::uint32_t src_width, std::uint32_t src_height,
               std::uint32_t src_stride, const SourceRegion& region, std::uint32_t out_width,
               std::uint32_t out_height, FrameBuffer* out) override;
  void Shutdown() override;

 private:
  // 目标缓冲按尺寸复用：每次 Scale 都重新分配会在 30fps 下把分配器打满（与 GDI 版同一个理由）。
  bool EnsureBuffer(std::uint32_t width, std::uint32_t height);

  std::vector<std::uint8_t> buffer_;
  std::uint32_t width_{0};
  std::uint32_t height_{0};
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_FRAME_SCALER_CPU_HPP_
