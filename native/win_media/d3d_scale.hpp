// GPU 上的「裁一块 + 缩到目标尺寸」：WGC/DXGI 交出来的帧本来就在 D3D11 表面上，
// 在它离开 GPU 之前缩好，读回的就只有目标尺寸（1080×606 = 2.6MB，而不是 1920×1080 = 8.3MB）。
//
// 为什么必须有这一份（NYCD-113 的实测）：读回 8.3MB 之后再用 GDI 的 HALFTONE 重采样，
// 那一跳 p50 9.6ms / p95 21ms，占掉 33.3ms 帧预算的一半；而读回本身只要 4–5ms。
// 换句话说 CPU 缩放是整条管线里最贵的一跳，而它做的是一次 1.8 倍下采样 —— 正好是
// 视频处理器（ID3D11VideoDevice/ID3D11VideoContext）天生要做的事。
//
// 为什么用 VideoProcessor 而不是自写像素着色器：D3D11 的视频处理器是**唯一**不需要
// 运行时着色器编译（D3DCompile 要 d3dcompiler_47.dll，产品安装包里没有）也能缩放
// 任意纹理的路径，而且在集显/独显/驱动禁用硬编的机器上都能用（能力要用
// CheckVideoProcessorFormat 现查，查不到就如实 NotSupported，让调用方退回 CPU 路径）。
//
// 与 frame_scaler_gdi.hpp 的分工：那一份是「CPU 兜底」（任何机器无条件可用），
// 这一份是「源还在 GPU 上时」的快路。两者输出尺寸口径一致，但不能互相替代：
// GpuFrameScaler 拿不到 CPU 指针，GdiFrameScaler 拿不到纹理。

#ifndef NYCDESK_WIN_MEDIA_D3D_SCALE_HPP_
#define NYCDESK_WIN_MEDIA_D3D_SCALE_HPP_

#include "win_internal.hpp"

namespace nycdesk {
namespace media {
namespace win {

class D3dFrameDownscaler {
 public:
  D3dFrameDownscaler() = default;
  D3dFrameDownscaler(const D3dFrameDownscaler&) = delete;
  D3dFrameDownscaler& operator=(const D3dFrameDownscaler&) = delete;
  ~D3dFrameDownscaler();

  void Reset() noexcept;

  // 把 src 的 region（源像素）缩到 out_width×out_height，结果纹理交给 *out（本对象持有，
  // 下一次 Scale 前有效）。region 必须是整帧或帧内矩形：越界在这里当非法参数拒绝，
  // 不裁到帧内 —— 与 FrameScalerBase 同一条理由（静默裁剪会让 1:1 比对整体错位）。
  Status Scale(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* src,
               const RECT& region, std::uint32_t out_width, std::uint32_t out_height,
               ID3D11Texture2D** out);

 private:
  // 处理器与枚举器按 (输入尺寸, 输出尺寸) 复用：Blt 本身不吃重建，但枚举器建一次要几十微秒，
  // 逐帧建会在 30fps 下白白烧掉 1% 的 CPU。
  Status EnsureProcessor(ID3D11Device* device, std::uint32_t in_width, std::uint32_t in_height,
                         std::uint32_t out_width, std::uint32_t out_height);

  ComPtr<ID3D11VideoDevice> video_device_;
  ComPtr<ID3D11VideoContext> video_context_;
  ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
  ComPtr<ID3D11VideoProcessor> processor_;
  ComPtr<ID3D11Texture2D> output_;
  ComPtr<ID3D11VideoProcessorOutputView> output_view_;
  // 输入视图要求纹理带 D3D11_BIND_* 之外的一些属性，而 WGC 的帧池纹理是系统建的、
  // 我们控制不了它的 bind flags。建不成视图时先把帧 CopyResource 到这块自己的纹理上再建 ——
  // 一次块拷贝（单帧约 0.3ms 量级）远小于回 CPU 缩放的 15ms。
  ComPtr<ID3D11Texture2D> mirror_;
  ComPtr<ID3D11VideoProcessorInputView> input_view_;
  bool input_view_on_source_{false};

  std::uint32_t in_width_{0};
  std::uint32_t in_height_{0};
  std::uint32_t out_width_{0};
  std::uint32_t out_height_{0};
  // 能力检查只做一次（建枚举器 + 查 BGRA 输入输出）：它是设备的属性，逐帧问没有意义。
  bool format_checked_{false};
  bool format_ok_{false};
};

}  // namespace win
}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_D3D_SCALE_HPP_
