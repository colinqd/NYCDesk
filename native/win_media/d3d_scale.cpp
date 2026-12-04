#include "d3d_scale.hpp"

namespace nycdesk {
namespace media {
namespace win {
namespace {

// 全范围的 RGB 色彩空间：D3D11 的视频处理器默认按 **视频** 口径处理（limited range +
// BT.601 矩阵）。RGB→RGB 的 Blt 所以为「不需要转换」，但驱动把这个设置当真时，
// 0 会变成 16、255 会变成 235 —— 表现为整屏发灰、黑底变浅灰，而耗时一切正常。
// 所以流与输出两侧都显式钉成全范围。
//
// 为什么不是「测一测默认值对不对」：默认值随驱动版本变化，而这是一个跨 12 个以上
// 驱动的产品；把口径钉死在代码里，才不会在某块卡上突然开始发灰。
D3D11_VIDEO_PROCESSOR_COLOR_SPACE FullRangeRgb() noexcept {
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE space{};
  space.Usage = 1;  // video_processing：不做播放侧的对比度/亮度扩展
  space.RGB_Range = 0;
  space.YCbCr_Matrix = 0;
  space.YCbCr_xvYCC = 0;
  space.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
  return space;
}

}  // namespace

D3dFrameDownscaler::~D3dFrameDownscaler() { Reset(); }

void D3dFrameDownscaler::Reset() noexcept {
  input_view_.Reset();
  mirror_.Reset();
  output_view_.Reset();
  output_.Reset();
  processor_.Reset();
  enumerator_.Reset();
  video_context_.Reset();
  video_device_.Reset();
  in_width_ = 0;
  in_height_ = 0;
  out_width_ = 0;
  out_height_ = 0;
  format_checked_ = false;
  format_ok_ = false;
}

Status D3dFrameDownscaler::EnsureProcessor(ID3D11Device* device, std::uint32_t in_width,
                                           std::uint32_t in_height, std::uint32_t out_width,
                                           std::uint32_t out_height) {
  if (processor_ != nullptr && in_width == in_width_ && in_height == in_height_ &&
      out_width == out_width_ && out_height == out_height_) {
    return Status::Ok;
  }
  // 尺寸变了：整条处理器链重建。只重建枚举器与处理器，设备与视频上下文复用。
  input_view_.Reset();
  mirror_.Reset();
  output_view_.Reset();
  output_.Reset();
  processor_.Reset();
  enumerator_.Reset();

  D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
  content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  content.InputFrameRate = DXGI_RATIONAL{30, 1};
  content.InputWidth = in_width;
  content.InputHeight = in_height;
  content.OutputFrameRate = DXGI_RATIONAL{30, 1};
  content.OutputWidth = out_width;
  content.OutputHeight = out_height;
  content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

  HRESULT hr = video_device_->CreateVideoProcessorEnumerator(&content, enumerator_.ReleaseAndGetAddressOf());
  if (FAILED(hr) || enumerator_ == nullptr) {
    return StatusFromHr(hr);
  }

  if (!format_checked_) {
    // BGRA 必须同时是输入与输出格式：只查输入的话，「能读不能写」的驱动会在
    // CreateVideoProcessorOutputView 那一刻才失败，错误点离原因很远。
    UINT flags = 0;
    hr = enumerator_->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &flags);
    format_ok_ = SUCCEEDED(hr) &&
                 (flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) != 0 &&
                 (flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) != 0;
    format_checked_ = true;
  }
  if (!format_ok_) {
    enumerator_.Reset();
    return Status::NotSupported;
  }

  hr = video_device_->CreateVideoProcessor(enumerator_.Get(), 0, processor_.ReleaseAndGetAddressOf());
  if (FAILED(hr) || processor_ == nullptr) {
    enumerator_.Reset();
    return StatusFromHr(hr);
  }

  D3D11_TEXTURE2D_DESC output_desc{};
  output_desc.Width = out_width;
  output_desc.Height = out_height;
  output_desc.MipLevels = 1;
  output_desc.ArraySize = 1;
  output_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  output_desc.SampleDesc.Count = 1;
  output_desc.Usage = D3D11_USAGE_DEFAULT;
  // RENDER_TARGET 是输出视图的硬要求（CreateVideoProcessorOutputView 的原话），
  // SHADER_RESOURCE 留给「以后直接从这块表面做 GPU 色彩转换」—— 现在没人用它。
  output_desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  // 纹理属于**设备**，不属于视频设备接口（ID3D11VideoDevice 上只有视图与处理器的入口）。
  hr = device->CreateTexture2D(&output_desc, nullptr, output_.ReleaseAndGetAddressOf());
  if (FAILED(hr) || output_ == nullptr) {
    processor_.Reset();
    enumerator_.Reset();
    return StatusFromHr(hr);
  }

  D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output_view_desc{};
  output_view_desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
  output_view_desc.Texture2D.MipSlice = 0;
  hr = video_device_->CreateVideoProcessorOutputView(output_.Get(), enumerator_.Get(), &output_view_desc,
                                                     output_view_.ReleaseAndGetAddressOf());
  if (FAILED(hr) || output_view_ == nullptr) {
    output_.Reset();
    processor_.Reset();
    enumerator_.Reset();
    return StatusFromHr(hr);
  }

  // 处理器创建后一次性把「口径」钉住：格式、色彩空间、目标矩形。逐帧重设只会有开销。
  video_context_->VideoProcessorSetStreamFrameFormat(processor_.Get(), 0,
                                                     D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  const D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb = FullRangeRgb();
  video_context_->VideoProcessorSetStreamColorSpace(processor_.Get(), 0, &rgb);
  video_context_->VideoProcessorSetOutputColorSpace(processor_.Get(), &rgb);
  video_context_->VideoProcessorSetOutputTargetRect(processor_.Get(), FALSE, nullptr);
  video_context_->VideoProcessorSetStreamAlpha(processor_.Get(), 0, FALSE, 1.0f);

  in_width_ = in_width;
  in_height_ = in_height;
  out_width_ = out_width;
  out_height_ = out_height;
  return Status::Ok;
}

Status D3dFrameDownscaler::Scale(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* src,
                                 const RECT& region, std::uint32_t out_width, std::uint32_t out_height,
                                 ID3D11Texture2D** out) {
  if (device == nullptr || context == nullptr || src == nullptr || out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (out_width < 2 || out_height < 2) {
    return Status::InvalidArgument;
  }

  if (video_device_ == nullptr) {
    // 视频设备/上下文与捕获共用同一个 D3D11 设备：跨设备做 Blt 在 D3D11 里根本不存在，
    // 而 WGC 的纹理只属于建它的那块设备。
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(video_device_.ReleaseAndGetAddressOf()))) ||
        FAILED(context->QueryInterface(IID_PPV_ARGS(video_context_.ReleaseAndGetAddressOf()))) ||
        video_device_ == nullptr || video_context_ == nullptr) {
      // feature level 9 的 WARP/老驱动没有视频设备。调用方据此退回 CPU 缩放，
      // 而不是把整级捕获判成失败（画面还在，只是缩在 CPU 上）。
      video_device_.Reset();
      video_context_.Reset();
      return Status::NotSupported;
    }
  }

  D3D11_TEXTURE2D_DESC src_desc{};
  src->GetDesc(&src_desc);
  if (src_desc.SampleDesc.Count != 1) {
    return Status::NotSupported;  // 多重采样表面不能给视频处理器当输入
  }
  if (region.left < 0 || region.top < 0 || region.right > static_cast<LONG>(src_desc.Width) ||
      region.bottom > static_cast<LONG>(src_desc.Height) || region.right <= region.left ||
      region.bottom <= region.top) {
    return Status::InvalidArgument;
  }

  const Status prepared = EnsureProcessor(device, src_desc.Width, src_desc.Height, out_width, out_height);
  if (!IsOk(prepared)) {
    return prepared;
  }

  // 输入视图：先直接建在源纹理上。WGC 的帧池纹理是系统建的，我们不知道它的 bind flags，
  // 建不成时就 CopyResource 到自己的镜像纹理上再建 —— 那块拷贝是 GPU 内部的，不进 CPU。
  //
  // ⚠ 视图必须是**局部**的，用完立刻释放：它持有源纹理的引用，而 WGC 的帧池只有 3 个槽位，
  // 槽位被我们按住就再也不会进新帧（实测：留着视图时 2 帧之后 Acquire 永远 Timeout）。
  input_view_.Reset();
  D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input_desc{};
  input_desc.FourCC = 0;
  input_desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
  input_desc.Texture2D.MipSlice = 0;
  input_desc.Texture2D.ArraySlice = 0;
  HRESULT hr = video_device_->CreateVideoProcessorInputView(src, enumerator_.Get(), &input_desc,
                                                            input_view_.ReleaseAndGetAddressOf());
  input_view_on_source_ = SUCCEEDED(hr) && input_view_ != nullptr;
  if (!input_view_on_source_) {
    if (mirror_ == nullptr) {
      D3D11_TEXTURE2D_DESC mirror_desc = src_desc;
      mirror_desc.Usage = D3D11_USAGE_DEFAULT;
      mirror_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
      mirror_desc.CPUAccessFlags = 0;
      mirror_desc.MipLevels = 1;
      mirror_desc.ArraySize = 1;
      mirror_desc.MiscFlags = 0;
      hr = device->CreateTexture2D(&mirror_desc, nullptr, mirror_.ReleaseAndGetAddressOf());
      if (FAILED(hr) || mirror_ == nullptr) {
        mirror_.Reset();
        return StatusFromHr(hr);
      }
    }
    context->CopyResource(mirror_.Get(), src);
    hr = video_device_->CreateVideoProcessorInputView(mirror_.Get(), enumerator_.Get(), &input_desc,
                                                      input_view_.ReleaseAndGetAddressOf());
    if (FAILED(hr) || input_view_ == nullptr) {
      return StatusFromHr(hr);
    }
  }

  video_context_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &region);
  const RECT dest{0, 0, static_cast<LONG>(out_width), static_cast<LONG>(out_height)};
  video_context_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &dest);

  D3D11_VIDEO_PROCESSOR_STREAM stream{};
  stream.Enable = TRUE;
  stream.OutputIndex = 0;
  stream.InputFrameOrField = 0;
  stream.PastFrames = 0;
  stream.FutureFrames = 0;
  stream.pInputSurface = input_view_.Get();
  hr = video_context_->VideoProcessorBlt(processor_.Get(), output_view_.Get(), 0, 1, &stream);
  input_view_.Reset();  // 见上：按住源纹理会让帧池饿死
  if (FAILED(hr)) {
    // 上一次的 output_view_ 可能已经失效（驱动重置/表面被回收）：整条链重建后重试一次。
    // 只重试一次 —— 反复重建会把一次真实的驱动不兼容变成每帧几十毫秒的空转。
    Reset();
    const Status rebuilt = Scale(device, context, src, region, out_width, out_height, out);
    if (!IsOk(rebuilt)) {
      return StatusFromHr(hr);
    }
    return rebuilt;
  }
  // 交出去就算数：CopyTo 会 AddRef，调用方拿到的是自己持有的引用（见头注释的现场说明）。
  // 这一行以前是 `*out = output_.Get()` —— 借出而不计数，调用方的 ComPtr 每帧替我们
  // Release 一次，第三帧前后把输出纹理与输出视图一起销毁。
  const HRESULT copied = output_.CopyTo(out);
  if (FAILED(copied)) {
    return StatusFromHr(copied);
  }
  return Status::Ok;
}

}  // namespace win
}  // namespace media
}  // namespace nycdesk
