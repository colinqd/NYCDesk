// DXGI Desktop Duplication 后端（CaptureLevel::DxgiDuplication）。
//
// 为什么还留着它：WGC 在某些场景拿不到帧（受保护内容、部分老显卡驱动、窗口级 item 被 Closed），
// 而 Desktop Duplication 是唯一「直接读 DWM 合成结果」的路径；反过来 DXGI 在跨适配器
// （Optimus/APU+独显）与 HDR 桌面上会直接失败 —— 两条路径是互补的，不是备胎。
//
// 有效语义（与 WGC 的差异，必须在报告里如实写，否则上层会按 WGC 的假设去用它）：
//   * **光标由本层补**：Desktop Duplication 的桌面图里没有鼠标指针（指针形状/位置是另一套
//     接口）。本层每帧把系统光标合进读回缓冲（capture_cursor.cpp + cursor_bake.hpp），
//     与 GDI 路径共用同一份合成实现 —— 光标能跟上，靠的是 Dup 在「只有指针变了」时
//     也会返回一帧（DXGI_OUTDUPL_FRAME_INFO.PointerPosition 的更新就在这条路径上）；
//   * 帧由**内容变化**驱动：桌面静止时 AcquireNextFrame 会一直等到超时；
//   * DXGI_ERROR_ACCESS_LOST（切分辨率/全屏/显示器插拔/安全桌面）后复制会话永久失效，
//     必须重新 Init —— 本类只把 access_lost 标出来，不在内部偷偷重建（重建要换设备，
//     会让上层手里的 FrameBuffer 悬垂）；
//   * 桌面格式可能是 HDR（R10G10B10A2 / R16G16B16A16_FLOAT）。本层只支持 BGRA8，
//     其他格式返回 NotSupported 而不是截断通道 —— 位宽错位出的画面「有内容」，最难查。

#include "win_internal.hpp"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace nycdesk {
namespace media {
namespace win {
namespace {

// AcquireNextFrame 的单次等待上限（毫秒）。
// 取 60ms：大于一帧（60Hz 是 16.7ms）留出抖动余量，又不会让「桌面完全静止」的场景
// 把采集线程卡住太久（上层按 max_fps 决定多久调一次 Acquire）。
constexpr DWORD kAcquireTimeoutMs = 60;

// 这块输出是不是「我们要的那块」：矩形完全一致，且（拿得到父适配器时）父适配器 LUID 也对上。
// 只看矩形不够 —— 克隆投屏时同一矩形会在两块适配器上各出现一次，那正是要分开的情况。
bool OutputMatches(IDXGIOutput* output, const RECT& rect, std::uint64_t expected_luid) {
  if (output == nullptr) {
    return false;
  }
  DXGI_OUTPUT_DESC desc{};
  if (FAILED(output->GetDesc(&desc))) {
    return false;
  }
  if (desc.DesktopCoordinates.left != rect.left || desc.DesktopCoordinates.top != rect.top ||
      desc.DesktopCoordinates.right != rect.right || desc.DesktopCoordinates.bottom != rect.bottom) {
    return false;
  }
  const std::uint64_t owner = OutputOwnerLuid(output);
  return expected_luid == 0 || owner == 0 || owner == expected_luid;
}

// 在**选中的**那块适配器上重新定位这块输出。
//
// 为什么要重新找一遍而不是直接用 FindOutputAdapter 给的序号：那个序号是「在哪块适配器的
// 输出表里枚举到的」。设备按父适配器 LUID 建（PickCaptureAdapter 的规则），一旦两者不是同一块，
// 序号就未必成立。在别的输出上开复制会把另一块屏的画面当成用户的屏发出去 —— 比失败严重得多，
// 所以找不到就如实返回 DXGI_ERROR_NOT_FOUND。
HRESULT ResolveOutput(IDXGIAdapter1* adapter, const OutputAdapterRef& ref, const RECT& rect,
                      IDXGIOutput** out) {
  if (adapter == nullptr || out == nullptr) {
    return E_INVALIDARG;
  }
  *out = nullptr;
  ComPtr<IDXGIOutput> self_reported;
  if (SUCCEEDED(adapter->EnumOutputs(ref.output_index, self_reported.ReleaseAndGetAddressOf())) &&
      OutputMatches(self_reported.Get(), rect, ref.expected_luid)) {
    *out = self_reported.Detach();
    return S_OK;
  }
  for (UINT index = 0;; ++index) {
    ComPtr<IDXGIOutput> candidate;
    if (adapter->EnumOutputs(index, candidate.ReleaseAndGetAddressOf()) == DXGI_ERROR_NOT_FOUND) {
      break;
    }
    if (OutputMatches(candidate.Get(), rect, ref.expected_luid)) {
      *out = candidate.Detach();
      return S_OK;
    }
  }
  return DXGI_ERROR_NOT_FOUND;
}

}  // namespace

DxgiCapture::DxgiCapture() noexcept = default;

DxgiCapture::~DxgiCapture() { Shutdown(); }

CaptureLevel DxgiCapture::level() const noexcept { return CaptureLevel::DxgiDuplication; }

Status DxgiCapture::SetCursorBaking(bool enabled) {
  // 合成在本层（Acquire 里每帧 CompositeCursor），所以"关掉"就是别再合成 —— 不需要重建
  // 复制会话。这一点与 WGC 不同，也是为什么这条开关必须留在后端接口上：调用方不该知道
  // 「哪一级要重建、哪一级只是查一个 bool」。
  cursor_baked_ = enabled;
  return Status::Ok;
}

Status DxgiCapture::Init(const CaptureRequest& request) {
  Shutdown();
  MonitorRecord target;
  const Status target_status = BeginCaptureInit(request, &target);
  if (!IsOk(target_status)) {
    return target_status;
  }
  display_id_ = target.info.id;
  origin_x_ = target.rect.left;
  origin_y_ = target.rect.top;
  cursor_baked_ = request.allow_cursor;

  // 1) 找到目标输出在哪块适配器上。Desktop Duplication 必须用**该输出所属适配器**创建设备，
  //    跨适配器会返回 DXGI_ERROR_UNSUPPORTED（Optimus 机器上这是最常见的失败原因）。
  //    枚举与「完全一致」的判定只有一份（FindOutputAdapter → MatchOutputAdapter），
  //    WGC 走同一个函数 —— 两份拷贝迟早有一份会把「克隆显示取第一条」的规则写歪。
  const OutputAdapterRef target_adapter = FindOutputAdapter(target.rect);
  const int adapter_index = target_adapter.adapter_index;

  if (adapter_index < 0) {
    // 枚举不到对应输出：虚拟显示器驱动 / 远程会话 / 只暴露一块「伪」输出的情况。
    ReportCaptureFailureHr("dxgi", L"EnumAdapters1/EnumOutputs", DXGI_ERROR_NOT_FOUND);
    return Status::NotFound;
  }

  // 2) 在该适配器上建设备，再取输出并开启复制
  Status status = CreateDeviceBundle(adapter_index, &bundle_);
  if (!IsOk(status)) {
    return CaptureFailureStatus("dxgi", L"CreateDeviceBundle", status);
  }

  ComPtr<IDXGIFactory1> factory;
  HRESULT hr = ::CreateDXGIFactory1(IID_PPV_ARGS(factory.ReleaseAndGetAddressOf()));
  if (FAILED(hr)) {
    return CaptureFailureHr("dxgi", L"CreateDXGIFactory1", hr);
  }
  ComPtr<IDXGIAdapter1> adapter;
  hr = factory->EnumAdapters1(static_cast<UINT>(adapter_index), adapter.ReleaseAndGetAddressOf());
  if (FAILED(hr)) {
    Shutdown();
    return StatusFromHr(hr);
  }
  ComPtr<IDXGIOutput> output;
  hr = ResolveOutput(adapter.Get(), target_adapter, target.rect, output.ReleaseAndGetAddressOf());
  if (FAILED(hr)) {
    // 选中的适配器上找不到这块输出（重定向之后序号/枚举表对不上）：如实失败，别在别的输出上开复制。
    ReportCaptureFailureHr("dxgi", L"EnumOutputs", hr);
    ReportCaptureAdapter("dxgi", L"DuplicateOutputAdapter", target_adapter, adapter.Get());
    Shutdown();
    return StatusFromHr(hr);
  }
  ComPtr<IDXGIOutput1> output1;
  hr = output.As(&output1);
  if (FAILED(hr) || output1 == nullptr) {
    ReportCaptureFailureHr("dxgi", L"IDXGIOutput1", FAILED(hr) ? hr : E_NOINTERFACE);
    Shutdown();
    return (FAILED(hr)) ? StatusFromHr(hr) : Status::NotSupported;
  }

  IDXGIOutputDuplication* duplication = nullptr;
  hr = output1->DuplicateOutput(bundle_.device.Get(), &duplication);
  if (FAILED(hr)) {
    ReportCaptureFailureHr("dxgi", L"DuplicateOutput", hr);
    // 再补一行适配器身份：0x887A0004（UNSUPPORTED）在 Optimus/APU+独显机器上是
    // 「输出枚举在这块适配器上，但桌面其实由另一块合成」的签名。没有适配器名，
    // 这句话在报告里就无法复核（是独显？还是 Microsoft Basic Render Driver？）。
    ReportCaptureAdapter("dxgi", L"DuplicateOutputAdapter", target_adapter, adapter.Get());
    // E_ACCESSDENIED：Session 0 / 安全桌面 / 另一进程已占满 4 个复制会话；
    // DXGI_ERROR_UNSUPPORTED：跨适配器或驱动不支持。两者都必须显式报出来，
    // 不能笼统写成「DXGI 失败」—— 前者换个会话就能好，后者只能换路径。
    Shutdown();
    return StatusFromHr(hr);
  }
  duplication_.Attach(duplication);
  access_lost_ = false;
  pending_release_ = false;
  acquire_failure_reported_ = false;
  ReportCaptureReady("dxgi", cursor_baked_);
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
    ReportCaptureFailureHr("dxgi", L"AcquireNextFrame", hr);
    access_lost_ = true;
    return Status::IoError;
  }
  if (FAILED(hr)) {
    // 每帧都失败时不刷屏：这一级要么被阶梯换掉、要么一直错，一条就够定位。
    if (!acquire_failure_reported_) {
      acquire_failure_reported_ = true;
      ReportCaptureFailureHr("dxgi", L"AcquireNextFrame", hr);
    }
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

  // 桌面复制不含指针（见文件头）：这里按当前屏幕坐标把它合进读回缓冲。
  if (cursor_baked_) {
    CursorState cursor;
    if (ReadSystemCursor(&cursor)) {
      media::CompositeCursor(cursor.shape, cursor.screen_x, cursor.screen_y, origin_x_, origin_y_, buffer_.data(),
                             static_cast<std::int32_t>(layout_.width), static_cast<std::int32_t>(layout_.height),
                             layout_.stride);
    }
  }

  last_timestamp_us_ = NowMicros();
  FillFrameFromLayout(layout_, buffer_.data(), buffer_.size(), display_id_, last_timestamp_us_, cursor_baked_, out);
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
  origin_x_ = 0;
  origin_y_ = 0;
  cursor_baked_ = false;
  acquire_failure_reported_ = false;
}

}  // namespace win
}  // namespace media
}  // namespace nycdesk
