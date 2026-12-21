#include "nycdesk/unlock/desktop_dup.hpp"

#include <windows.h>

#include <d3d11.h>
#include <dxgi1_2.h>

#include "win_detail.hpp"

namespace nycdesk {
namespace unlock {

namespace {

// COM 指针的最小 RAII：MinGW 与 MSVC 都能编，不引入 WRL。
template <typename T>
struct ComPtr {
  T* value{nullptr};
  ~ComPtr() {
    if (value != nullptr) {
      value->Release();
    }
  }
  ComPtr() = default;
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;
  T** out() { return &value; }
  void Reset() {
    if (value != nullptr) {
      value->Release();
      value = nullptr;
    }
  }
};

std::string HrText(const char* what, HRESULT hr) {
  return detail::Win32Text(what, static_cast<DWORD>(hr));
}

}  // namespace

struct DesktopDuplicator::Impl {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<IDXGIOutputDuplication> duplication;
  ComPtr<ID3D11Texture2D> staging;
  std::uint32_t staging_width{0};
  std::uint32_t staging_height{0};
};

DesktopDuplicator::DesktopDuplicator() : impl_(new Impl()) {}

DesktopDuplicator::~DesktopDuplicator() = default;

bool DesktopDuplicator::ready() const { return impl_ != nullptr && impl_->duplication.value != nullptr; }

void DesktopDuplicator::Reset() {
  if (impl_ == nullptr) {
    return;
  }
  impl_->staging.Reset();
  impl_->staging_width = 0;
  impl_->staging_height = 0;
  impl_->duplication.Reset();
  impl_->context.Reset();
  impl_->device.Reset();
}

bool DesktopDuplicator::Init(std::string* detail) {
  if (impl_ == nullptr) {
    return false;
  }
  Reset();
  // 硬件设备优先；安全桌面上拿不到硬件设备时退 WARP（DDA 对 WARP 不保证可用，所以
  // 失败就如实报，由调用方退回 PrintWindow）。
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                       D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
  HRESULT hr = E_FAIL;
  for (const D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
    D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_10_0;
    hr = ::D3D11CreateDevice(nullptr, type, nullptr, 0, levels,
                             static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
                             D3D11_SDK_VERSION, impl_->device.out(), &got, impl_->context.out());
    if (SUCCEEDED(hr) && impl_->device.value != nullptr) {
      break;
    }
    impl_->device.Reset();
    impl_->context.Reset();
  }
  if (FAILED(hr) || impl_->device.value == nullptr) {
    if (detail != nullptr) {
      *detail = HrText("D3D11CreateDevice 失败", hr);
    }
    Reset();
    return false;
  }

  ComPtr<IDXGIDevice> dxgi_device;
  hr = impl_->device.value->QueryInterface(__uuidof(IDXGIDevice),
                                           reinterpret_cast<void**>(dxgi_device.out()));
  if (FAILED(hr) || dxgi_device.value == nullptr) {
    if (detail != nullptr) {
      *detail = HrText("QueryInterface(IDXGIDevice) 失败", hr);
    }
    Reset();
    return false;
  }
  ComPtr<IDXGIAdapter> adapter;
  hr = dxgi_device.value->GetAdapter(adapter.out());
  if (FAILED(hr) || adapter.value == nullptr) {
    if (detail != nullptr) {
      *detail = HrText("IDXGIDevice::GetAdapter 失败", hr);
    }
    Reset();
    return false;
  }
  ComPtr<IDXGIOutput> output;
  hr = adapter.value->EnumOutputs(0, output.out());
  if (FAILED(hr) || output.value == nullptr) {
    if (detail != nullptr) {
      *detail = HrText("IDXGIAdapter::EnumOutputs 失败", hr);
    }
    Reset();
    return false;
  }
  ComPtr<IDXGIOutput1> output1;
  hr = output.value->QueryInterface(__uuidof(IDXGIOutput1),
                                    reinterpret_cast<void**>(output1.out()));
  if (FAILED(hr) || output1.value == nullptr) {
    if (detail != nullptr) {
      *detail = HrText("QueryInterface(IDXGIOutput1) 失败", hr);
    }
    Reset();
    return false;
  }
  hr = output1.value->DuplicateOutput(impl_->device.value, impl_->duplication.out());
  if (FAILED(hr) || impl_->duplication.value == nullptr) {
    if (detail != nullptr) {
      *detail = HrText("IDXGIOutput1::DuplicateOutput 失败", hr);
    }
    Reset();
    return false;
  }
  return true;
}

DesktopDuplicator::Acquire DesktopDuplicator::AcquireFrame(
    std::uint32_t* out, std::uint32_t out_stride_pixels, std::uint32_t out_width,
    std::uint32_t out_height, std::uint32_t* frame_width, std::uint32_t* frame_height,
    std::string* detail) {
  if (impl_ == nullptr || impl_->duplication.value == nullptr || out == nullptr) {
    return Acquire::kFailed;
  }
  DXGI_OUTDUPL_FRAME_INFO info{};
  ComPtr<IDXGIResource> resource;
  // 超时 0：这一拍没有新帧就立刻返回，让采集循环继续做别的事（注入、心跳）。
  const HRESULT hr =
      impl_->duplication.value->AcquireNextFrame(0, &info, resource.out());
  if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
    return Acquire::kNoFrame;
  }
  if (hr == DXGI_ERROR_ACCESS_LOST) {
    // 桌面切换 / 分辨率变化 / 安全桌面进出：复制会话永久失效，必须重新 Init。
    // 这是 MS 文档明列的正常信号，不是故障。
    if (detail != nullptr) {
      *detail = "DXGI_ERROR_ACCESS_LOST（桌面已切换，需要重新初始化）";
    }
    return Acquire::kAccessLost;
  }
  if (FAILED(hr) || resource.value == nullptr) {
    if (detail != nullptr) {
      *detail = HrText("AcquireNextFrame 失败", hr);
    }
    return Acquire::kFailed;
  }
  // 拿到帧之后无论成败都必须 ReleaseFrame：漏掉一次，下一次 AcquireNextFrame 永远返回
  // DXGI_ERROR_INVALID_CALL。
  struct FrameGuard {
    IDXGIOutputDuplication* duplication;
    ~FrameGuard() { duplication->ReleaseFrame(); }
  } frame_guard{impl_->duplication.value};

  ComPtr<ID3D11Texture2D> texture;
  const HRESULT tex_hr = resource.value->QueryInterface(
      __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(texture.out()));
  if (FAILED(tex_hr) || texture.value == nullptr) {
    if (detail != nullptr) {
      *detail = HrText("QueryInterface(ID3D11Texture2D) 失败", tex_hr);
    }
    return Acquire::kFailed;
  }
  D3D11_TEXTURE2D_DESC desc{};
  texture.value->GetDesc(&desc);
  if (frame_width != nullptr) {
    *frame_width = desc.Width;
  }
  if (frame_height != nullptr) {
    *frame_height = desc.Height;
  }

  // 暂存纹理按帧尺寸建一次，之后复用（每帧重建是纯浪费）。
  if (impl_->staging.value == nullptr || impl_->staging_width != desc.Width ||
      impl_->staging_height != desc.Height) {
    impl_->staging.Reset();
    D3D11_TEXTURE2D_DESC staging_desc = desc;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.BindFlags = 0;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging_desc.MiscFlags = 0;
    staging_desc.ArraySize = 1;
    staging_desc.MipLevels = 1;
    const HRESULT stage_hr =
        impl_->device.value->CreateTexture2D(&staging_desc, nullptr, impl_->staging.out());
    if (FAILED(stage_hr) || impl_->staging.value == nullptr) {
      if (detail != nullptr) {
        *detail = HrText("CreateTexture2D(暂存) 失败", stage_hr);
      }
      return Acquire::kFailed;
    }
    impl_->staging_width = desc.Width;
    impl_->staging_height = desc.Height;
  }

  impl_->context.value->CopyResource(impl_->staging.value, texture.value);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  const HRESULT map_hr = impl_->context.value->Map(impl_->staging.value, 0, D3D11_MAP_READ, 0, &mapped);
  if (FAILED(map_hr)) {
    if (detail != nullptr) {
      *detail = HrText("Map(暂存) 失败", map_hr);
    }
    return Acquire::kFailed;
  }
  const std::uint32_t copy_w = desc.Width < out_width ? desc.Width : out_width;
  const std::uint32_t copy_h = desc.Height < out_height ? desc.Height : out_height;
  const auto* src = static_cast<const std::uint8_t*>(mapped.pData);
  for (std::uint32_t row = 0; row < copy_h; ++row) {
    const auto* src_row = reinterpret_cast<const std::uint32_t*>(src + static_cast<std::size_t>(row) * mapped.RowPitch);
    std::uint32_t* dst_row = out + static_cast<std::size_t>(row) * out_stride_pixels;
    for (std::uint32_t col = 0; col < copy_w; ++col) {
      dst_row[col] = src_row[col];
    }
  }
  impl_->context.value->Unmap(impl_->staging.value, 0);
  return Acquire::kFrame;
}

}  // namespace unlock
}  // namespace nycdesk
