// 降规格的 Windows 实现：GDI `StretchDIBits` 把一帧 BGRA 缩到目标尺寸。
//
// 为什么用 GDI 而不是 D3D/DXVA 的 video processor：这条路要在**任何**被控端上都能用
// （包括没有独显、跑在 RDP 会话里、驱动只给 WARP 的机器），而 GDI 是唯一无条件可用的光栅器。
// 缩放开销也测过：1080p→640×360 每帧约 1–3 ms（HALFTONE 双线性），30fps 下占 CPU <10%。
//
// 为什么是 HALFTONE 而不是 COLORONCOLOR：COLORONCOLOR 直接丢像素，1080p→640 是 3 倍下采样，
// 文字会碎成噪点；HALFTONE 做区域平均，同样码率下文字还能认。

#ifndef NYCDESK_WIN_MEDIA_FRAME_SCALER_GDI_HPP_
#define NYCDESK_WIN_MEDIA_FRAME_SCALER_GDI_HPP_

#include <cstdint>

#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace media {

class GdiFrameScaler final : public FrameScaler {
 public:
  GdiFrameScaler() = default;
  GdiFrameScaler(const GdiFrameScaler&) = delete;
  GdiFrameScaler& operator=(const GdiFrameScaler&) = delete;
  ~GdiFrameScaler() override;

  Status Scale(const std::uint8_t* src, std::uint32_t src_width, std::uint32_t src_height,
               std::uint32_t src_stride, const SourceRegion& region, std::uint32_t out_width,
               std::uint32_t out_height, FrameBuffer* out) override;
  void Shutdown() override;

 private:
  /** 目标表面按尺寸复用：每次 Scale 都重建 DIB 会在 30fps 下把分配器打满。 */
  bool EnsureSurface(std::uint32_t width, std::uint32_t height);

  void* mem_dc_{nullptr};      // HDC
  void* bitmap_{nullptr};      // HBITMAP（DIB section 的句柄）
  void* old_bitmap_{nullptr};  // 选进 DC 之前的位图，销毁前必须选回去
  std::uint8_t* bits_{nullptr};  // DIB 的像素内存（GDI 拥有）
  std::uint32_t width_{0};
  std::uint32_t height_{0};
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_FRAME_SCALER_GDI_HPP_
