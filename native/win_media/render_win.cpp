// W2.1 Windows 视频渲染器：D3D11 设备 + 跨进程共享纹理（交给 Flutter Texture）。
//
// 设计要点与理由：
//   * 上层只看到 media::VideoRenderer（viewer.hpp 的冻结契约），D3D11 句柄不出这一层；
//   * 共享纹理用 legacy DXGI 共享句柄（D3D11_RESOURCE_MISC_SHARED）：
//     Flutter/ANGLE 的 EGL_D3D_TEXTURE_2D_SHARE_HANDLE_ANGLE 只能用
//     ID3D11Device::OpenSharedResource 打开 legacy 句柄；NT 句柄（SHARED_NTHANDLE）
//     会让引擎绑定空表面、显示黑屏。与 Flutter 官方 fvp 播放器同一共享模型。
//     Present 后 Flush 提交 GPU 工作，让 ANGLE 看到新像素；同一 immediate context
//     命令有序，无需 KEYEDMUTEX。
//   * 本端**不做**任何回读：Present 里回读会把 UI 线程拖进 GPU 等待（viewer.hpp 纪律 2）。
//     回读只在 tests 的探针里走 staging，属测试路径；
//   * Present/Resize/ReadBackBgra 全在一把内部锁内：UI 线程（窗口尺寸变化、模拟帧）
//     与解码线程（会话落帧）并发用同一个 immediate context，而 ID3D11DeviceContext
//     不是线程安全的。帧就绪回调**在锁外**触发，否则会与 FFI 的 state 锁形成反序死锁；
//   * 帧尺寸与纹理尺寸不必相等：帧按等比内缩居中落进纹理，多出来的部分是黑边。
//     为什么允许不相等：建纹理时还不知道远端分辨率，拒绝超尺寸帧的后果是「1080p 远端
//     全黑且无日志」。上层收到首帧的真实尺寸后会把纹理重建成同一尺寸，此后缩放退化为
//     恒等（逐像素对齐，NV12 路径的采样也是 1:1）；
//   * BGRA8 与 NV12 两条来源路径：解码器统一输出 NV12（decoder_mf.cpp:516），
//     而 NV12→BGRA 在 common 里**没有**实现（只有 BGRA→NV12），所以 NV12 必须走 GPU 着色器，
//     不能在这里写一个平台私有的色彩转换（那就是第二份公式）。
//
// 色彩口径：BT.601 limited（16..235 / 16..240），与 native/common/src/media/bgra_to_nv12.cpp
// 完全一致；若将来改 BT.709，两处必须一起改并在 SPS VUI 里声明。

#include "win_internal.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <vector>

namespace nycdesk {
namespace media {
// 命名空间而非匿名命名空间：导出符号的 C 入口在全局作用域，需要能写出这个类型名。
// 类型本身仍只在本 TU 定义/使用，外部看不到。
namespace detail {

using win::ComPtr;

// 全屏三角形 + NV12 → BGRA 的 BT.601 limited 解码。
// 用 SV_VertexID 生成几何：不需要顶点缓冲/输入布局，也就没有「顶点格式和着色器对不上」这类事故。
// 两个 pixel shader 共用同一个全屏三角形：视口（viewport）决定它落在目标纹理的哪一块，
// 所以「帧与纹理同尺寸」是恒等缩放的一种特例，不需要两条几何路径。
constexpr char kShaderSource[] = R"(
Texture2D<float>  y_plane  : register(t0);
Texture2D<float2> uv_plane : register(t1);
Texture2D<float4> bgra_plane : register(t0);
SamplerState      point_sampler : register(s0);

struct VsOut {
  float4 pos : SV_Position;
  float2 uv  : TEXCOORD0;
};

VsOut Vsmain(uint vertex_id : SV_VertexID) {
  float2 uv = float2((vertex_id << 1) & 2, vertex_id & 2);
  VsOut result;
  result.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
  result.uv = uv;
  return result;
}

float4 Psmain(VsOut input) : SV_Target {
  float y  = y_plane.SampleLevel(point_sampler, input.uv, 0).r;
  float2 c = uv_plane.SampleLevel(point_sampler, input.uv, 0).rg;
  // limited range → 归一化：Y' = (y*255-16)/219，Cb/Cr = (c*255-128)/224。
  float yy = (y * 255.0 - 16.0) / 219.0;
  float cb = (c.x * 255.0 - 128.0) / 224.0;
  float cr = (c.y * 255.0 - 128.0) / 224.0;
  float r = yy + 1.402 * cr;
  float g = yy - 0.344136 * cb - 0.714136 * cr;
  float b = yy + 1.772 * cb;
  return float4(saturate(r), saturate(g), saturate(b), 1.0);
}

// BGRA 直通：只在帧尺寸与纹理不一致时用来等比内缩。源已按 B8G8R8A8 布局上传，
// 这里不做任何通道重排（重排一次就等于多一份色彩约定，和上面的 BT.601 公式一样要两边同步）。
float4 PsBgra(VsOut input) : SV_Target {
  float4 c = bgra_plane.SampleLevel(point_sampler, input.uv, 0);
  return float4(c.rgb, 1.0);
}
)";

// D3D11 的 Texture2D 边长上限（feature level 11_0）。超过它 CreateTexture2D 只会回
// E_INVALIDARG，把原因提前归类成「尺寸不支持」比让上层去猜 HRESULT 有用。
constexpr std::uint32_t kMaxTextureDimension = 16384u;

class WinVideoRenderer final : public VideoRenderer {
 public:
  WinVideoRenderer() noexcept = default;
  ~WinVideoRenderer() override { Shutdown(); }

  WinVideoRenderer(const WinVideoRenderer&) = delete;
  WinVideoRenderer& operator=(const WinVideoRenderer&) = delete;

  void SetFlutterTextureId(std::uint64_t id) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    flutter_texture_id_ = id;
  }

  // W2.4 frame pump: Present 成功后由本渲染器同步通知上层（FFI event callback →
  // Dart → Flutter 引擎 MarkTextureFrameAvailable）。不新建线程、不做回读。
  void SetFrameReadyCallback(win::FrameReadyCallback callback, void* ctx) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    frame_ready_ = callback;
    frame_ctx_ = ctx;
  }

  Status Init(const RenderTarget& target) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (shutdown_) {
      return Status::InvalidArgument;  // Shutdown 之后不得复活（viewer.hpp 纪律 3）
    }
    if (target.width == 0 || target.height == 0) {
      return Status::InvalidArgument;
    }
    if (!bundle_.ready()) {
      const Status created = win::CreateDeviceBundle(-1, &bundle_);
      if (!IsOk(created)) {
        return created;
      }
    }
    const Status sized = EnsureSharedTexture(target.width, target.height);
    if (!IsOk(sized)) {
      return sized;
    }
    flutter_texture_id_ = target.native_handle;
    initialized_ = true;
    return Status::Ok;
  }

  Status Present(const FrameBuffer& decoded) override {
    Status status = Status::Internal;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!initialized_ || shutdown_ || shared_ == nullptr) {
        return Status::InvalidArgument;
      }
      switch (decoded.format) {
        case PixelFmt::BGRA8:
          status = PresentBgra(decoded);
          break;
        case PixelFmt::NV12:
          status = PresentNv12(decoded);
          break;
        case PixelFmt::RGBA8:
          // 通道序不同不是「近似可接受」的问题：静默按 BGRA 处理会得到红蓝互换的画面。
          last_failure_ = win::FrameFailure::kFormatUnsupported;
          status = Status::NotSupported;
          break;
        default:
          last_failure_ = win::FrameFailure::kFormatUnsupported;
          status = Status::NotSupported;
          break;
      }
      // 设备丢失之后，上面所有**void 返回**的 D3D 调用（UpdateSubresource / CopySubresourceRegion
      // / Draw / Flush / Unmap）都静默无效 —— 于是每条路径都会走到"成功"，上层收到 FRAME_READY
      // 而画面永远停在最后一帧，日志里一个字都没有。返回成功之前必须问一次设备状态，
      // 把「画面不动了」如实报成 kDeviceLost，上层才有机会重建设备。
      if (IsOk(status)) {
        status = CheckDeviceHealth();
      }
    }
    // 回调必须在锁外：它会一路走到 FFI 的 state 锁，而 FFI 侧存在「持 state 锁调用
    // Init/Resize」的路径；锁内回调就把 state→renderer 与 renderer→state 变成反序死锁。
    if (IsOk(status)) {
      NotifyFrameReady(decoded.width, decoded.height);
    }
    return status;
  }

  Status Resize(std::uint16_t width, std::uint16_t height) override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (shutdown_ || !initialized_ || width == 0 || height == 0) {
      return Status::InvalidArgument;
    }
    // 重建共享纹理：旧句柄随之失效，调用方（W2.4 的 FFI）必须重新取句柄并重注册纹理。
    return EnsureSharedTexture(width, height);
  }

  void Shutdown() override {
    std::lock_guard<std::mutex> lock(mutex_);
    if (shutdown_) {
      return;  // 幂等：会话层在 BYE / 通道 Closed / 析构三处都会调
    }
    shutdown_ = true;
    initialized_ = false;
    frame_ready_ = nullptr;
    frame_ctx_ = nullptr;
    ReleaseTargets();
    vs_.Reset();
    ps_.Reset();
    ps_bgra_.Reset();
    sampler_.Reset();
    raster_.Reset();
    bundle_.Reset();
  }

  // 测试探针：共享纹理句柄（0 = 尚未 Init）。
  std::uint64_t SharedHandleForTest() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(shared_handle_));
  }

  // 测试探针：最近一次 Present 失败的原因（0 = 无失败）。
  std::int32_t LastFrameFailure() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<std::int32_t>(last_failure_);
  }

  // 测试探针：把当前共享纹理回读成紧密 BGRA8。产品路径不会调用。
  Status ReadBackBgra(std::vector<std::uint8_t>* out, std::uint32_t* out_width, std::uint32_t* out_height,
                      std::uint32_t* out_stride) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (out == nullptr || out_width == nullptr || out_height == nullptr || out_stride == nullptr) {
      return Status::InvalidArgument;
    }
    if (shared_ == nullptr) {
      return Status::InvalidArgument;
    }
    D3D11_TEXTURE2D_DESC desc{};
    shared_->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;

    ComPtr<ID3D11Texture2D> staging;
    HRESULT hr = bundle_.device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf());
    if (FAILED(hr)) {
      return win::StatusFromHr(hr);
    }
    // Same device + immediate context: commands are ordered, no keyed mutex.
    bundle_.context->CopyResource(staging.Get(), shared_.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = bundle_.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) {
      return win::StatusFromHr(hr);
    }
    const std::uint32_t width = desc.Width;
    const std::uint32_t height = desc.Height;
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 4u;
    out->resize(row_bytes * height);
    const auto* base = static_cast<const std::uint8_t*>(mapped.pData);
    for (std::uint32_t row = 0; row < height; ++row) {
      std::memcpy(out->data() + static_cast<std::size_t>(row) * row_bytes,
                  base + static_cast<std::size_t>(row) * mapped.RowPitch, row_bytes);
    }
    bundle_.context->Unmap(staging.Get(), 0);
    *out_width = width;
    *out_height = height;
    *out_stride = static_cast<std::uint32_t>(row_bytes);
    return Status::Ok;
  }

 private:
  // 帧在纹理里的落位：等比缩放后居中，两边留黑。纹理尺寸与远端分辨率是两件独立的事，
  // 只有 0.3 之后（纹理按真实帧尺寸重建）它才退化成「铺满」。
  struct ViewportFit {
    float left{0.0f};
    float top{0.0f};
    float width{0.0f};
    float height{0.0f};
    bool covers_texture{false};
  };

  ViewportFit FitIntoTexture(std::uint32_t frame_width, std::uint32_t frame_height) const noexcept {
    const double scale = std::min(static_cast<double>(width_) / static_cast<double>(frame_width),
                                  static_cast<double>(height_) / static_cast<double>(frame_height));
    // 向下取整：宁可少一个像素，也不要因为四舍五入让视口越出纹理（越界部分会被裁掉，
    // 表现为画面右/下边缘少一列）。
    const std::uint32_t fit_width =
        std::min<std::uint32_t>(width_, static_cast<std::uint32_t>(frame_width * scale));
    const std::uint32_t fit_height =
        std::min<std::uint32_t>(height_, static_cast<std::uint32_t>(frame_height * scale));
    ViewportFit fit{};
    fit.width = static_cast<float>(fit_width);
    fit.height = static_cast<float>(fit_height);
    fit.left = static_cast<float>((width_ - fit_width) / 2u);
    fit.top = static_cast<float>((height_ - fit_height) / 2u);
    fit.covers_texture = (fit_width == width_ && fit_height == height_);
    return fit;
  }

  void BeginDraw(const ViewportFit& fit) {
    // 视口不覆盖整张纹理时先刷黑：共享纹理是复用的，上一帧（或重建后的未定义内容）
    // 会留在黑边里，看起来像「画面边上粘着旧内容」。黑边必须是看得见的黑。
    if (!fit.covers_texture) {
      const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
      bundle_.context->ClearRenderTargetView(rtv_.Get(), black);
    }
    D3D11_VIEWPORT viewport{};
    viewport.TopLeftX = fit.left;
    viewport.TopLeftY = fit.top;
    viewport.Width = fit.width;
    viewport.Height = fit.height;
    viewport.MaxDepth = 1.0f;
    ID3D11RenderTargetView* targets[1] = {rtv_.Get()};
    bundle_.context->OMSetRenderTargets(1, targets, nullptr);
    bundle_.context->RSSetViewports(1, &viewport);
    bundle_.context->RSSetState(raster_.Get());
    bundle_.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    bundle_.context->VSSetShader(vs_.Get(), nullptr, 0);
  }

  void EndDraw() {
    // 解绑：避免下一帧 Map 同一张上传纹理时仍有「已被 GPU 引用」的旧视图。
    ID3D11ShaderResourceView* no_views[2] = {nullptr, nullptr};
    bundle_.context->PSSetShaderResources(0, 2, no_views);
    bundle_.context->OMSetRenderTargets(0, nullptr, nullptr);
    bundle_.context->Flush();  // submit GPU work so ANGLE sees the new pixels
  }

  // HRESULT 失败既回 Status 也记原因：设备丢失和「其它内部错」在 Status 上都是 Internal，
  // 上层却必须分开处理（前者只能重建设备，后者可以等下一帧）。
  Status PublishFailure(long hr) noexcept {
    last_failure_ = (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
                        ? win::FrameFailure::kDeviceLost
                        : win::FrameFailure::kOther;
    return win::StatusFromHr(hr);
  }

  // 必须在锁内调用，且只在本次 Present 其它步骤都成功之后。
  Status CheckDeviceHealth() noexcept {
    const std::int32_t reason = static_cast<std::int32_t>(bundle_.device->GetDeviceRemovedReason());
    const win::FrameFailure failure = win::ClassifyDeviceRemovedReason(reason);
    if (failure == win::FrameFailure::kNone) {
      return Status::Ok;
    }
    last_failure_ = failure;
    return win::StatusFromHr(reason);
  }

  // 必须在锁外调用（见 Present 的注释）。
  void NotifyFrameReady(std::uint16_t width, std::uint16_t height) const noexcept {
    win::FrameReadyCallback callback = nullptr;
    void* ctx = nullptr;
    std::int64_t texture_id = 0;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      callback = frame_ready_;
      ctx = frame_ctx_;
      texture_id = static_cast<std::int64_t>(flutter_texture_id_);
    }
    if (callback != nullptr) {
      callback(ctx, texture_id, width, height);
    }
  }

  Status EnsureSharedTexture(std::uint16_t width, std::uint16_t height) {
    if (shared_ != nullptr && width_ == width && height_ == height) {
      return Status::Ok;
    }
    ReleaseTargets();
    if (!bundle_.ready()) {
      return Status::Internal;
    }

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.CPUAccessFlags = 0;
    // Use a legacy DXGI shared handle (D3D11_RESOURCE_MISC_SHARED), NOT an NT
    // handle. Flutter/ANGLE opens GPU-surface external textures with
    // ID3D11Device::OpenSharedResource (legacy) via
    // EGL_D3D_TEXTURE_2D_SHARE_HANDLE_ANGLE; an NT handle exported by
    // CreateSharedHandle cannot be opened that way, so the engine binds an
    // empty surface and shows black even though Present succeeds. This is the
    // same sharing model Flutter's own fvp video player uses and is required
    // for kFlutterDesktopGpuSurfaceTypeDxgiSharedHandle to work.
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;

    ComPtr<ID3D11Texture2D> texture;
    HRESULT hr = bundle_.device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf());
    if (FAILED(hr)) {
      return win::StatusFromHr(hr);
    }
    ComPtr<IDXGIResource> resource;
    hr = texture.As(&resource);
    if (FAILED(hr)) {
      return win::StatusFromHr(hr);
    }
    HANDLE handle = nullptr;
    hr = resource->GetSharedHandle(&handle);  // legacy shared handle
    if (FAILED(hr)) {
      return win::StatusFromHr(hr);
    }
    ComPtr<ID3D11RenderTargetView> rtv;
    hr = bundle_.device->CreateRenderTargetView(texture.Get(), nullptr, rtv.GetAddressOf());
    if (FAILED(hr)) {
      ::CloseHandle(handle);
      return win::StatusFromHr(hr);
    }

    shared_ = std::move(texture);
    shared_handle_ = handle;
    rtv_ = std::move(rtv);
    width_ = width;
    height_ = height;
    return Status::Ok;
  }

  Status PresentBgra(const FrameBuffer& frame) {
    if (frame.data == nullptr || frame.width == 0 || frame.height == 0 ||
        frame.width > kMaxTextureDimension || frame.height > kMaxTextureDimension) {
      last_failure_ = win::FrameFailure::kSizeUnsupported;
      return Status::InvalidArgument;
    }
    if (frame.stride < static_cast<std::uint32_t>(frame.width) * 4u) {
      last_failure_ = win::FrameFailure::kFrameInvalid;
      return Status::InvalidArgument;
    }
    const std::size_t needed = static_cast<std::size_t>(frame.stride) * (frame.height - 1u) +
                               static_cast<std::size_t>(frame.width) * 4u;
    if (frame.size < needed) {
      last_failure_ = win::FrameFailure::kFrameInvalid;
      return Status::InvalidArgument;
    }
    if (!EnsureUploadTexture(frame.width, frame.height)) {
      last_failure_ = win::FrameFailure::kOther;
      return Status::Internal;
    }

    D3D11_BOX box{};
    box.left = 0;
    box.top = 0;
    box.front = 0;
    box.right = frame.width;
    box.bottom = frame.height;
    box.back = 1;
    bundle_.context->UpdateSubresource(upload_tex_.Get(), 0, &box, frame.data, frame.stride, 0);

    // 尺寸完全一致（0.3 之后的常态）走拷贝：这是唯一逐字节可断言的路径，也是最快的，
    // 不值得为「统一走着色器」把精确性换成肉眼看不出的采样误差。
    if (frame.width == width_ && frame.height == height_) {
      bundle_.context->CopySubresourceRegion(shared_.Get(), 0, 0, 0, 0, upload_tex_.Get(), 0, &box);
      bundle_.context->Flush();
      last_failure_ = win::FrameFailure::kNone;
      return Status::Ok;
    }

    // 尺寸不一致：等比内缩进纹理，而不是拒帧（拒帧的后果是用户看着黑屏，且没人知道为什么）。
    const Status piped = EnsurePipeline();
    if (!IsOk(piped)) {
      last_failure_ = win::FrameFailure::kOther;
      return piped;
    }
    const ViewportFit fit = FitIntoTexture(frame.width, frame.height);
    BeginDraw(fit);
    bundle_.context->PSSetShader(ps_bgra_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* view = upload_srv_.Get();
    bundle_.context->PSSetShaderResources(0, 1, &view);
    bundle_.context->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    bundle_.context->Draw(3, 0);
    EndDraw();
    last_failure_ = win::FrameFailure::kNone;
    return Status::Ok;
  }

  Status PresentNv12(const FrameBuffer& frame) {
    if (frame.data == nullptr || frame.width == 0 || frame.height == 0 ||
        frame.width > kMaxTextureDimension || frame.height > kMaxTextureDimension) {
      last_failure_ = win::FrameFailure::kSizeUnsupported;
      return Status::InvalidArgument;
    }
    if ((frame.width & 1u) != 0u || (frame.height & 1u) != 0u) {
      last_failure_ = win::FrameFailure::kFrameInvalid;
      return Status::InvalidArgument;  // NV12 的 UV 平面要求偶数尺寸
    }
    if (frame.stride < frame.width) {
      last_failure_ = win::FrameFailure::kFrameInvalid;
      return Status::InvalidArgument;
    }
    const std::size_t y_bytes = static_cast<std::size_t>(frame.stride) * frame.height;
    const std::size_t uv_bytes = static_cast<std::size_t>(frame.stride) * (frame.height / 2u);
    if (frame.size < y_bytes + uv_bytes) {
      last_failure_ = win::FrameFailure::kFrameInvalid;
      return Status::InvalidArgument;
    }
    const Status ready = EnsurePlaneTextures(frame.width, frame.height);
    if (!IsOk(ready)) {
      last_failure_ = win::FrameFailure::kOther;
      return ready;
    }

    // Y 平面：每行 frame.width 字节。
    D3D11_MAPPED_SUBRESOURCE mapped{};
    HRESULT hr = bundle_.context->Map(y_tex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(hr)) {
      return PublishFailure(hr);
    }
    for (std::uint32_t row = 0; row < frame.height; ++row) {
      std::memcpy(static_cast<std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(row) * mapped.RowPitch,
                  frame.data + static_cast<std::size_t>(row) * frame.stride, frame.width);
    }
    bundle_.context->Unmap(y_tex_.Get(), 0);

    // UV 平面：每行 frame.width 字节（宽/2 个 R8G8 纹素）；紧跟 Y 平面之后。
    const std::uint8_t* uv_src = frame.data + y_bytes;
    hr = bundle_.context->Map(uv_tex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(hr)) {
      return PublishFailure(hr);
    }
    for (std::uint32_t row = 0; row < frame.height / 2u; ++row) {
      std::memcpy(static_cast<std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(row) * mapped.RowPitch,
                  uv_src + static_cast<std::size_t>(row) * frame.stride, frame.width);
    }
    bundle_.context->Unmap(uv_tex_.Get(), 0);

    // Legacy shared texture on the same immediate context: no keyed mutex.
    const ViewportFit fit = FitIntoTexture(frame.width, frame.height);
    BeginDraw(fit);
    bundle_.context->PSSetShader(ps_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* views[2] = {y_srv_.Get(), uv_srv_.Get()};
    bundle_.context->PSSetShaderResources(0, 2, views);
    bundle_.context->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    bundle_.context->Draw(3, 0);
    EndDraw();
    last_failure_ = win::FrameFailure::kNone;
    return Status::Ok;
  }


  bool EnsureUploadTexture(std::uint16_t width, std::uint16_t height) {
    if (upload_tex_ != nullptr && upload_width_ == width && upload_height_ == height) {
      return true;
    }
    upload_tex_.Reset();
    upload_srv_.Reset();
    D3D11_TEXTURE2D_DESC desc{};
    // 上传纹理按**帧**尺寸建，不按纹理尺寸：帧比纹理大时按纹理尺寸建根本装不下这一帧，
    // 而 UpdateSubresource 的盒越界只会得到静默失败或 E_INVALIDARG。
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;  // 拷贝源 + 缩放时的采样源
    HRESULT hr = bundle_.device->CreateTexture2D(&desc, nullptr, upload_tex_.GetAddressOf());
    if (FAILED(hr)) {
      return false;
    }
    hr = bundle_.device->CreateShaderResourceView(upload_tex_.Get(), nullptr,
                                                 upload_srv_.GetAddressOf());
    if (FAILED(hr)) {
      upload_tex_.Reset();
      return false;
    }
    upload_width_ = width;
    upload_height_ = height;
    return true;
  }

  Status EnsurePlaneTextures(std::uint16_t width, std::uint16_t height) {
    if (y_tex_ != nullptr && plane_width_ == width && plane_height_ == height) {
      return EnsurePipeline();  // 纹理已在，但上次若在着色器阶段失败，这里必须重试
    }
    y_tex_.Reset();
    uv_tex_.Reset();
    y_srv_.Reset();
    uv_srv_.Reset();

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    HRESULT hr = bundle_.device->CreateTexture2D(&desc, nullptr, y_tex_.GetAddressOf());
    if (FAILED(hr)) {
      return win::StatusFromHr(hr);
    }
    desc.Width = width / 2u;
    desc.Height = height / 2u;
    desc.Format = DXGI_FORMAT_R8G8_UNORM;
    hr = bundle_.device->CreateTexture2D(&desc, nullptr, uv_tex_.GetAddressOf());
    if (FAILED(hr)) {
      return win::StatusFromHr(hr);
    }
    hr = bundle_.device->CreateShaderResourceView(y_tex_.Get(), nullptr, y_srv_.GetAddressOf());
    if (FAILED(hr)) {
      return win::StatusFromHr(hr);
    }
    hr = bundle_.device->CreateShaderResourceView(uv_tex_.Get(), nullptr, uv_srv_.GetAddressOf());
    if (FAILED(hr)) {
      return win::StatusFromHr(hr);
    }
    plane_width_ = width;
    plane_height_ = height;
    return EnsurePipeline();
  }

  Status EnsurePipeline() {
    if (vs_ != nullptr && ps_ != nullptr) {
      return Status::Ok;
    }
    if (pipeline_failed_) {
      return Status::Internal;  // 着色器编译失败是确定性的，不按帧重试/重打印
    }
    pipeline_failed_ = true;  // 任何一步失败都停用；成功路径在末尾清掉
    ComPtr<ID3DBlob> vs_blob;
    ComPtr<ID3DBlob> ps_blob;
    ComPtr<ID3DBlob> errors;
    HRESULT hr = ::D3DCompile(kShaderSource, sizeof(kShaderSource) - 1u, "nv12_render", nullptr, nullptr,
                              "Vsmain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, vs_blob.GetAddressOf(),
                              errors.GetAddressOf());
    if (FAILED(hr)) {
      win::NoteCaptureError(L"render_shader_vs", hr);
      if (errors != nullptr) {
        std::fprintf(stderr, "render: vs compiler says: %s\n",
                     static_cast<const char*>(errors->GetBufferPointer()));
      }
      return win::StatusFromHr(hr);
    }
    errors.Reset();
    hr = ::D3DCompile(kShaderSource, sizeof(kShaderSource) - 1u, "nv12_render", nullptr, nullptr, "Psmain",
                      "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, ps_blob.GetAddressOf(), errors.GetAddressOf());
    if (FAILED(hr)) {
      win::NoteCaptureError(L"render_shader_ps", hr);
      if (errors != nullptr) {
        std::fprintf(stderr, "render: ps compiler says: %s\n",
                     static_cast<const char*>(errors->GetBufferPointer()));
      }
      return win::StatusFromHr(hr);
    }
    ComPtr<ID3DBlob> ps_bgra_blob;
    errors.Reset();
    hr = ::D3DCompile(kShaderSource, sizeof(kShaderSource) - 1u, "bgra_render", nullptr, nullptr, "PsBgra",
                      "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, ps_bgra_blob.GetAddressOf(),
                      errors.GetAddressOf());
    if (FAILED(hr)) {
      win::NoteCaptureError(L"render_shader_ps_bgra", hr);
      if (errors != nullptr) {
        std::fprintf(stderr, "render: bgra ps compiler says: %s\n",
                     static_cast<const char*>(errors->GetBufferPointer()));
      }
      return win::StatusFromHr(hr);
    }
    hr = bundle_.device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr,
                                            vs_.GetAddressOf());
    if (FAILED(hr)) {
      std::fprintf(stderr, "render: CreateVertexShader failed hr=0x%08lx\n", static_cast<unsigned long>(hr));
      return win::StatusFromHr(hr);
    }
    hr = bundle_.device->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr,
                                           ps_.GetAddressOf());
    if (FAILED(hr)) {
      std::fprintf(stderr, "render: CreatePixelShader failed hr=0x%08lx\n", static_cast<unsigned long>(hr));
      return win::StatusFromHr(hr);
    }
    hr = bundle_.device->CreatePixelShader(ps_bgra_blob->GetBufferPointer(), ps_bgra_blob->GetBufferSize(),
                                           nullptr, ps_bgra_.GetAddressOf());
    if (FAILED(hr)) {
      std::fprintf(stderr, "render: CreatePixelShader(bgra) failed hr=0x%08lx\n",
                   static_cast<unsigned long>(hr));
      return win::StatusFromHr(hr);
    }

    D3D11_SAMPLER_DESC sampler_desc{};
    sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
    hr = bundle_.device->CreateSamplerState(&sampler_desc, sampler_.GetAddressOf());
    if (FAILED(hr)) {
      std::fprintf(stderr, "render: CreateSamplerState failed hr=0x%08lx\n", static_cast<unsigned long>(hr));
      return win::StatusFromHr(hr);
    }

    // 全屏三角形在屏幕空间是顺时针还是逆时针取决于手算坐标；直接关掉剔除，
    // 免得某次改 UV 方向就把画面剔没了（这类 bug 表现为「窗口全黑」）。
    D3D11_RASTERIZER_DESC raster_desc{};
    raster_desc.FillMode = D3D11_FILL_SOLID;
    raster_desc.CullMode = D3D11_CULL_NONE;
    raster_desc.DepthClipEnable = TRUE;
    hr = bundle_.device->CreateRasterizerState(&raster_desc, raster_.GetAddressOf());
    if (FAILED(hr)) {
      std::fprintf(stderr, "render: CreateRasterizerState failed hr=0x%08lx\n", static_cast<unsigned long>(hr));
      return win::StatusFromHr(hr);
    }
    pipeline_failed_ = false;
    return Status::Ok;
  }

  void ReleaseTargets() noexcept {
    y_srv_.Reset();
    uv_srv_.Reset();
    y_tex_.Reset();
    uv_tex_.Reset();
    plane_width_ = 0;
    plane_height_ = 0;
    upload_tex_.Reset();
    upload_srv_.Reset();
    upload_width_ = 0;
    upload_height_ = 0;
    rtv_.Reset();
    shared_.Reset();
    if (shared_handle_ != nullptr) {
      ::CloseHandle(shared_handle_);
      shared_handle_ = nullptr;
    }
    width_ = 0;
    height_ = 0;
  }

  // 一把锁罩住所有 GPU 操作：UI 线程（texture_resize / simulate_frame）与解码线程
  // （会话落帧 Present）并发用同一个 ID3D11DeviceContext，而 context 不是线程安全的，
  // EnsureSharedTexture 还会 ReleaseTargets() 把纹理从正在绘制的线程脚下抽走。
  // 不复用 FFI 的 state 锁：落帧回调最终要拿 state 锁，混用会形成锁序依赖。
  mutable std::mutex mutex_;
  win::DeviceBundle bundle_;
  ComPtr<ID3D11Texture2D> shared_;
  HANDLE shared_handle_{nullptr};
  ComPtr<ID3D11RenderTargetView> rtv_;
  ComPtr<ID3D11Texture2D> upload_tex_;
  ComPtr<ID3D11ShaderResourceView> upload_srv_;
  ComPtr<ID3D11Texture2D> y_tex_;
  ComPtr<ID3D11Texture2D> uv_tex_;
  ComPtr<ID3D11ShaderResourceView> y_srv_;
  ComPtr<ID3D11ShaderResourceView> uv_srv_;
  ComPtr<ID3D11VertexShader> vs_;
  ComPtr<ID3D11PixelShader> ps_;
  ComPtr<ID3D11PixelShader> ps_bgra_;
  ComPtr<ID3D11SamplerState> sampler_;
  ComPtr<ID3D11RasterizerState> raster_;
  std::uint16_t width_{0};
  std::uint16_t height_{0};
  std::uint16_t plane_width_{0};
  std::uint16_t plane_height_{0};
  std::uint16_t upload_width_{0};
  std::uint16_t upload_height_{0};
  std::uint64_t flutter_texture_id_{0};
  win::FrameReadyCallback frame_ready_{nullptr};
  void* frame_ctx_{nullptr};
  win::FrameFailure last_failure_{win::FrameFailure::kNone};
  bool initialized_{false};
  bool shutdown_{false};
  bool pipeline_failed_{false};
};

}  // namespace detail

Status CreateVideoRenderer(VideoRenderer** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  auto* renderer = new (std::nothrow) detail::WinVideoRenderer();
  if (renderer == nullptr) {
    return Status::Internal;
  }
  *out = renderer;
  return Status::Ok;
}

void DestroyVideoRenderer(VideoRenderer* renderer) { delete renderer; }

}  // namespace media
}  // namespace nycdesk

// ---------------------------------------------------------------------------
// 测试探针（仅 ctest 使用）
// ---------------------------------------------------------------------------
namespace nycdesk {
namespace media {
namespace win {

void SetRendererFrameReadyCallback(void* renderer, FrameReadyCallback callback, void* ctx) {
  auto* self = dynamic_cast<detail::WinVideoRenderer*>(static_cast<VideoRenderer*>(renderer));
  if (self != nullptr) {
    self->SetFrameReadyCallback(callback, ctx);
  }
}

std::uint64_t RendererSharedHandleForTest(VideoRenderer* renderer) noexcept {
  auto* self = dynamic_cast<detail::WinVideoRenderer*>(renderer);
  return (self == nullptr) ? 0u : self->SharedHandleForTest();
}

FrameFailure ClassifyDeviceRemovedReason(std::int32_t reason) noexcept {
  // 与 PublishFailure 的区别：那里拿到的是**任意** HRESULT（Map 可能因内存不足失败），
  // 所以只认 REMOVED/RESET；这里拿到的是 GetDeviceRemovedReason 的专用返回值 ——
  // 它只要不是 S_OK，就必然说明这块设备已经不可用（HUNG / DRIVER_INTERNAL_ERROR
  // 同样只能重建设备），把其中任何一个算成"其它错误"都会让用户继续等一帧永不到来的画面。
  return (reason == S_OK) ? FrameFailure::kNone : FrameFailure::kDeviceLost;
}

std::int32_t RendererLastFrameFailure(void* renderer) noexcept {
  auto* self = dynamic_cast<detail::WinVideoRenderer*>(static_cast<VideoRenderer*>(renderer));
  return (self == nullptr) ? static_cast<std::int32_t>(FrameFailure::kNone) : self->LastFrameFailure();
}

Status ReadRendererBgraForTest(VideoRenderer* renderer, std::vector<std::uint8_t>* out_bgra,
                               std::uint32_t* out_width, std::uint32_t* out_height,
                               std::uint32_t* out_stride) {
  auto* self = dynamic_cast<detail::WinVideoRenderer*>(renderer);
  if (self == nullptr) {
    return Status::InvalidArgument;
  }
  return self->ReadBackBgra(out_bgra, out_width, out_height, out_stride);
}

}  // namespace win
}  // namespace media
}  // namespace nycdesk

// ---------------------------------------------------------------------------
// W2.4 FFI 的 C 入口
// ---------------------------------------------------------------------------
extern "C" void* CreateRendererForTexture(std::int64_t texture_id) {
  auto* renderer = new (std::nothrow) nycdesk::media::detail::WinVideoRenderer();
  if (renderer == nullptr) {
    return nullptr;
  }
  renderer->SetFlutterTextureId(static_cast<std::uint64_t>(texture_id));
  return renderer;
}

extern "C" void DestroyRendererForTexture(void* renderer) {
  delete static_cast<nycdesk::media::detail::WinVideoRenderer*>(renderer);
}
