// DXGI Desktop Duplication 后端（CaptureLevel::DxgiDuplication）。
//
// 为什么还留着它：WGC 在某些场景拿不到帧（受保护内容、部分老显卡驱动、窗口级 item 被 Closed），
// 而 Desktop Duplication 是唯一「直接读 DWM 合成结果」的路径；反过来 DXGI 在跨适配器
// （Optimus/APU+独显）与 HDR 桌面上会直接失败 —— 两条路径是互补的，不是备胎。
//
// 有效语义（与 WGC 的差异，必须在报告里如实写，否则上层会按 WGC 的假设去用它）：
//   * **不含光标**：Desktop Duplication 的桌面图里没有鼠标指针，光标形状/位置是另一套接口
//     （GetFramePointerShape + PointerPosition）。所以 cursor_baked 恒为 false，
//     上层必须自己叠光标；
//   * 帧由**内容变化**驱动：桌面静止时 AcquireNextFrame 会一直等到超时；
//   * DXGI_ERROR_ACCESS_LOST（切分辨率/全屏/显示器插拔/安全桌面）后复制会话永久失效，
//     必须重新 Init —— 本类只把 access_lost 标出来，不在内部偷偷重建（重建要换设备，
//     会让上层手里的 FrameBuffer 悬垂）；
//   * 桌面格式可能是 HDR（R10G10B10A2 / R16G16B16A16_FLOAT）。本层只支持 BGRA8，
//     其他格式返回 NotSupported 而不是截断通道 —— 位宽错位出的画面「有内容」，最难查。

#include "win_internal.hpp"

#include <algorithm>
#include <vector>

namespace nycdesk {
namespace media {
namespace win {
namespace {

// AcquireNextFrame 的单次等待上限（毫秒）。
// 取 60ms：大于一帧（60Hz 是 16.7ms）留出抖动余量，又不会让「桌面完全静止」的场景
// 把采集线程卡住太久（上层按 max_fps 决定多久调一次 Acquire）。
constexpr DWORD kAcquireTimeoutMs = 60;

bool SameRect(const RECT& lhs, const RECT& rhs) noexcept {
  return lhs.left == rhs.left && lhs.top == rhs.top && lhs.right == rhs.right && lhs.bottom == rhs.bottom;
}

}  // namespace

DxgiCapture::DxgiCapture() noexcept = default;

DxgiCapture::~DxgiCapture() { Shutdown(); }

CaptureLevel DxgiCapture::level() const noexcept { return CaptureLevel::DxgiDuplication; }

Status DxgiCapture::Init(const CaptureRequest& request) {
  Shutdown();
  EnsureDpiAwareness();

  const std::vector<MonitorRecord> monitors = EnumerateMonitors();
  const MonitorRecord* target = FindMonitor(monitors, request.display_id);
  if (target == nullptr) {
    return Status::NotFound;
  }
  display_id_ = target->info.id;
  allow_cursor_ = request.allow_cursor;

  // 1) 找到目标输出在哪块适配器上。Desktop Duplication 必须用**该输出所属适配器**创建设备，
  //    跨适配器会返回 DXGI_ERROR_UNSUPPORTED（Optimus 机器上这是最常见的失败原因）。
  ComPtr<IDXGIFactory1> factory;
  HRESULT hr = ::CreateDXGIFactory1(IID_PPV_ARGS(factory.ReleaseAndGetAddressOf()));
  if (FAILED(hr)) {
    return StatusFromHr(hr);
  }

  int adapter_index = -1;
  UINT output_index = 0;
  for (UINT adapter_pos = 0;; ++adapter_pos) {
    ComPtr<IDXGIAdapter1> adapter;
    if (factory->EnumAdapters1(adapter_pos, adapter.ReleaseAndGetAddressOf()) == DXGI_ERROR_NOT_FOUND) {
      break;
    }
    bool matched = false;
    for (UINT output_pos = 0;; ++output_pos) {
      ComPtr<IDXGIOutput> output;
      if (adapter->EnumOutputs(output_pos, output.ReleaseAndGetAddressOf()) == DXGI_ERROR_NOT_FOUND) {
        break;
      }
      DXGI_OUTPUT_DESC desc{};
      if (FAILED(output->GetDesc(&desc)) || desc.AttachedToDesktop == FALSE) {
        continue;
      }
      if (!SameRect(desc.DesktopCoordinates, target->rect)) {
        continue;
      }
      adapter_index = static_cast<int>(adapter_pos);
      output_index = output_pos;
      matched = true;
      break;
    }
    if (matched) {
      break;
    }
  }

  if (adapter_index < 0) {
    // 枚举不到对应输出：虚拟显示器驱动 / 远程会话 / 只暴露一块「伪」输出的情况。
    NoteCaptureError(L"EnumAdapters1/EnumOutputs", DXGI_ERROR_NOT_FOUND);
    return Status::NotFound;
  }

  // 2) 在该适配器上建设备，再取输出并开启复制
  Status status = CreateDeviceBundle(adapter_index, &bundle_);
  if (!IsOk(status)) {
    return status;
  }

  ComPtr<IDXGIAdapter1> adapter;
  hr = factory->EnumAdapters1(static_cast<UINT>(adapter_index), adapter.ReleaseAndGetAddressOf());
  if (FAILED(hr)) {
    Shutdown();
    return StatusFromHr(hr);
  }
  ComPtr<IDXGIOutput> output;
  hr = adapter->EnumOutputs(output_index, output.ReleaseAndGetAddressOf());
  if (FAILED(hr)) {
    Shutdown();
    return StatusFromHr(hr);
  }
  ComPtr<IDXGIOutput1> output1;
  hr = output.As(&output1);
  if (FAILED(hr) || output1 == nullptr) {
    Shutdown();
    return (FAILED(hr)) ? StatusFromHr(hr) : Status::NotSupported;
  }

  IDXGIOutputDuplication* duplication = nullptr;
  hr = output1->DuplicateOutput(bundle_.device.Get(), &duplication);
  if (FAILED(hr)) {
    NoteCaptureError(L"DuplicateOutput", hr);
    // E_ACCESSDENIED：Session 0 / 安全桌面 / 另一进程已占满 4 个复制会话；
    // DXGI_ERROR_UNSUPPORTED：跨适配器或驱动不支持。两者都必须显式报出来，
    // 不能笼统写成「DXGI 失败」—— 前者换个会话就能好，后者只能换路径。
    Shutdown();
    return StatusFromHr(hr);
  }
  duplication_.Attach(duplication);
  access_lost_ = false;
  pending_release_ = false;
  return Status::Ok;
}

Status DxgiCapture::Acquire(FrameBuffer* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (duplication_ == nullptr) {
    return Status::NotFound;
  }
  if (access_lost_) {
    return Status::IoError;
  }

  DXGI_OUTDUPL_FRAME_INFO info{};
  ComPtr<IDXGIResource> resource;
  const HRESULT hr = duplication_->AcquireNextFrame(kAcquireTimeoutMs, &info, resource.ReleaseAndGetAddressOf());
  if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
    // 桌面完全静止：这不是错误，是「这一轮没有新帧」（NoFrame 语义）。
    return Status::Timeout;
  }
  if (hr == DXGI_ERROR_ACCESS_LOST) {
    NoteCaptureError(L"AcquireNextFrame", hr);
    access_lost_ = true;
    return Status::IoError;
  }
  if (FAILED(hr)) {
    NoteCaptureError(L"AcquireNextFrame", hr);
    return StatusFromHr(hr);
  }

  Status status = Status::Internal;
  do {
    if (resource == nullptr) {
      status = Status::IoError;
      break;
    }
    ComPtr<ID3D11Texture2D> texture;
    const HRESULT texture_hr = resource.As(&texture);
    if (FAILED(texture_hr) || texture == nullptr) {
      status = (FAILED(texture_hr)) ? StatusFromHr(texture_hr) : Status::NotSupported;
      break;
    }
    status = reader_.Read(bundle_.device.Get(), bundle_.context.Get(), texture.Get(), &buffer_, &layout_);
  } while (false);

  // 无论成败都要 ReleaseFrame：漏掉一次，下一次 AcquireNextFrame 永远返回
  // DXGI_ERROR_INVALID_CALL，整条路径就此报废（而错误信息完全不指向真正的原因）。
  const HRESULT release_hr = duplication_->ReleaseFrame();
  pending_release_ = false;
  if (FAILED(release_hr) && IsOk(status)) {
    return StatusFromHr(release_hr);
  }
  if (!IsOk(status)) {
    return status;
  }

  last_timestamp_us_ = NowMicros();
  // Desktop Duplication 的桌面图**不含**光标（见文件头），允许光标也只是记录意图。
  FillFrameFromLayout(layout_, buffer_.data(), buffer_.size(), display_id_, last_timestamp_us_, false, out);
  return Status::Ok;
}

void DxgiCapture::Release(FrameBuffer* frame) {
  if (frame != nullptr) {
    frame->size = 0;
  }
}

std::vector<DisplayInfo> DxgiCapture::EnumerateDisplays() const { return ToDisplayInfos(EnumerateMonitors()); }

void DxgiCapture::Shutdown() {
  if (duplication_ != nullptr && pending_release_) {
    const HRESULT hr = duplication_->ReleaseFrame();
    (void)hr;
    pending_release_ = false;
  }
  duplication_.Reset();
  bundle_.Reset();
  reader_.Reset();
  buffer_.clear();
  buffer_.shrink_to_fit();
  layout_ = FrameLayout{};
  access_lost_ = false;
}

}  // namespace win
}  // namespace media
}  // namespace nycdesk
