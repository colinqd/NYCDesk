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
//   * BGRA8 与 NV12 两条来源路径：解码器统一输出 NV12（decoder_mf.cpp:516），
//     而 NV12→BGRA 在 common 里**没有**实现（只有 BGRA→NV12），所以 NV12 必须走 GPU 着色器，
//     不能在这里写一个平台私有的色彩转换（那就是第二份公式）。
//
// 色彩口径：BT.601 limited（16..235 / 16..240），与 native/common/src/media/bgra_to_nv12.cpp
// 完全一致；若将来改 BT.709，两处必须一起改并在 SPS VUI 里声明。

#include "win_internal.hpp"

#include <d3dcompiler.h>

#include <cstdio>
#include <cstring>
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
constexpr char kShaderSource[] = R"(
Texture2D<float>  y_plane  : register(t0);
Texture2D<float2> uv_plane : register(t1);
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
)";

class WinVideoRenderer final : public VideoRenderer {
 public:
  WinVideoRenderer() noexcept = default;
  ~WinVideoRenderer() override { Shutdown(); }

  WinVideoRenderer(const WinVideoRenderer&) = delete;
  WinVideoRenderer& operator=(const WinVideoRenderer&) = delete;

  void SetFlutterTextureId(std::uint64_t id) noexcept { flutter_texture_id_ = id; }

  // W2.4 frame pump: Present 成功后由本渲染器同步通知上层（FFI event callback →
  // Dart → Flutter 引擎 MarkTextureFrameAvailable）。不新建线程、不做回读。
  void SetFrameReadyCallback(win::FrameReadyCallback callback, void* ctx) noexcept {
    frame_ready_ = callback;
    frame_ctx_ = ctx;
  }
  void NotifyFrameReady() const noexcept {
    if (frame_ready_ != nullptr) {
      frame_ready_(frame_ctx_, static_cast<std::int64_t>(flutter_texture_id_));
    }
  }

  Status Init(const RenderTarget& target) override {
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
    if (!initialized_ || shutdown_ || shared_ == nullptr) {
      return Status::InvalidArgument;
    }
    switch (decoded.format) {
      case PixelFmt::BGRA8:
        return PresentBgra(decoded);
      case PixelFmt::NV12:
        return PresentNv12(decoded);
      case PixelFmt::RGBA8:
        // 通道序不同不是「近似可接受」的问题：静默按 BGRA 处理会得到红蓝互换的画面。
        return Status::NotSupported;
    }
    return Status::NotSupported;
  }

  Status Resize(std::uint16_t width, std::uint16_t height) override {
    if (shutdown_ || !initialized_ || width == 0 || height == 0) {
      return Status::InvalidArgument;
    }
    // 重建共享纹理：旧句柄随之失效，调用方（W2.4 的 FFI）必须重新取句柄并重注册纹理。
    return EnsureSharedTexture(width, height);
  }

  void Shutdown() override {
    if (shutdown_) {
      return;  // 幂等：会话层在 BYE / 通道 Closed / 析构三处都会调
    }
    shutdown_ = true;
    initialized_ = false;
    ReleaseTargets();
    vs_.Reset();
    ps_.Reset();
    sampler_.Reset();
    raster_.Reset();
    bundle_.Reset();
  }

  // 测试探针：共享纹理句柄（0 = 尚未 Init）。
  std::uint64_t SharedHandleForTest() const noexcept {
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(shared_handle_));
  }

  // 测试探针：把当前共享纹理回读成紧密 BGRA8。产品路径不会调用。
  Status ReadBackBgra(std::vector<std::uint8_t>* out, std::uint32_t* out_width, std::uint32_t* out_height,
                      std::uint32_t* out_stride) {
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
    if (frame.data == nullptr || frame.width == 0 || frame.height == 0) {
      return Status::InvalidArgument;
    }
    if (frame.width > width_ || frame.height > height_) {
      return Status::InvalidArgument;  // 超过共享纹理尺寸：先 Resize，不能截断显示
    }
    if (frame.stride < static_cast<std::uint32_t>(frame.width) * 4u) {
      return Status::InvalidArgument;
    }
    const std::size_t needed = static_cast<std::size_t>(frame.stride) * (frame.height - 1u) +
                               static_cast<std::size_t>(frame.width) * 4u;
    if (frame.size < needed) {
      return Status::InvalidArgument;
    }
    if (!EnsureUploadTexture()) {
      return Status::Internal;
    }

    D3D11_BOX box{};
    box.left = 0;
    box.top = 0;
    box.front = 0;
    box.right = frame.width;
    box.bottom = frame.height;
    box.back = 1;
    // 先更新私有纹理（普通资源，驱动走成熟路径），再拷进共享纹理。
    // Legacy shared texture on the same immediate context: no keyed mutex.
    // Flush submits the GPU work so ANGLE/Flutter can observe the new pixels.
    bundle_.context->UpdateSubresource(upload_tex_.Get(), 0, &box, frame.data, frame.stride, 0);
    bundle_.context->CopySubresourceRegion(shared_.Get(), 0, 0, 0, 0, upload_tex_.Get(), 0, &box);
    bundle_.context->Flush();
    NotifyFrameReady();
    return Status::Ok;
  }

  Status PresentNv12(const FrameBuffer& frame) {
    if (frame.data == nullptr || frame.width == 0 || frame.height == 0) {
      return Status::InvalidArgument;
    }
    if ((frame.width & 1u) != 0u || (frame.height & 1u) != 0u) {
      return Status::InvalidArgument;  // NV12 的 UV 平面要求偶数尺寸
    }
    if (frame.width > width_ || frame.height > height_) {
      return Status::InvalidArgument;
    }
    if (frame.stride < frame.width) {
      return Status::InvalidArgument;
    }
    const std::size_t y_bytes = static_cast<std::size_t>(frame.stride) * frame.height;
    const std::size_t uv_bytes = static_cast<std::size_t>(frame.stride) * (frame.height / 2u);
    if (frame.size < y_bytes + uv_bytes) {
      return Status::InvalidArgument;
    }
    const Status ready = EnsurePlaneTextures(frame.width, frame.height);
    if (!IsOk(ready)) {
      return ready;
    }

    // Y 平面：每行 frame.width 字节。
    D3D11_MAPPED_SUBRESOURCE mapped{};
    HRESULT hr = bundle_.context->Map(y_tex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(hr)) {
      return win::StatusFromHr(hr);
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
      return win::StatusFromHr(hr);
    }
    for (std::uint32_t row = 0; row < frame.height / 2u; ++row) {
      std::memcpy(static_cast<std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(row) * mapped.RowPitch,
                  uv_src + static_cast<std::size_t>(row) * frame.stride, frame.width);
    }
    bundle_.context->Unmap(uv_tex_.Get(), 0);

    // Legacy shared texture on the same immediate context: no keyed mutex.
    D3D11_VIEWPORT viewport{};
    viewport.Width = static_cast<float>(frame.width);
    viewport.Height = static_cast<float>(frame.height);
    viewport.MaxDepth = 1.0f;
    ID3D11RenderTargetView* targets[1] = {rtv_.Get()};
    bundle_.context->OMSetRenderTargets(1, targets, nullptr);
    bundle_.context->RSSetViewports(1, &viewport);
    bundle_.context->RSSetState(raster_.Get());
    bundle_.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    bundle_.context->VSSetShader(vs_.Get(), nullptr, 0);
    bundle_.context->PSSetShader(ps_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* views[2] = {y_srv_.Get(), uv_srv_.Get()};
    bundle_.context->PSSetShaderResources(0, 2, views);
    bundle_.context->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    bundle_.context->Draw(3, 0);
    // 解绑：避免下一帧 Map 同一张上传纹理时仍有「已被 GPU 引用」的旧视图。
    ID3D11ShaderResourceView* no_views[2] = {nullptr, nullptr};
    bundle_.context->PSSetShaderResources(0, 2, no_views);
    bundle_.context->OMSetRenderTargets(0, nullptr, nullptr);
    bundle_.context->Flush();  // submit GPU work so ANGLE sees the new pixels
    NotifyFrameReady();
    return Status::Ok;
  }

  bool EnsureUploadTexture() {
    if (upload_tex_ != nullptr) {
      return true;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width_;
    desc.Height = height_;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = 0;  // 只作为拷贝源
    return SUCCEEDED(bundle_.device->CreateTexture2D(&desc, nullptr, upload_tex_.GetAddressOf()));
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
    rtv_.Reset();
    shared_.Reset();
    if (shared_handle_ != nullptr) {
      ::CloseHandle(shared_handle_);
      shared_handle_ = nullptr;
    }
    width_ = 0;
    height_ = 0;
  }

  win::DeviceBundle bundle_;
  ComPtr<ID3D11Texture2D> shared_;
  HANDLE shared_handle_{nullptr};
  ComPtr<ID3D11RenderTargetView> rtv_;
  ComPtr<ID3D11Texture2D> upload_tex_;
  ComPtr<ID3D11Texture2D> y_tex_;
  ComPtr<ID3D11Texture2D> uv_tex_;
  ComPtr<ID3D11ShaderResourceView> y_srv_;
  ComPtr<ID3D11ShaderResourceView> uv_srv_;
  ComPtr<ID3D11VertexShader> vs_;
  ComPtr<ID3D11PixelShader> ps_;
  ComPtr<ID3D11SamplerState> sampler_;
  ComPtr<ID3D11RasterizerState> raster_;
  std::uint16_t width_{0};
  std::uint16_t height_{0};
  std::uint16_t plane_width_{0};
  std::uint16_t plane_height_{0};
  std::uint64_t flutter_texture_id_{0};
  win::FrameReadyCallback frame_ready_{nullptr};
  void* frame_ctx_{nullptr};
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
