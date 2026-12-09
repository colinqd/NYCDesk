// Windows.Graphics.Capture（WGC）后端：显示器捕获（CaptureLevel::WgcDisplay）与
// 窗口捕获（CaptureLevel::WgcWindow）共用一套实现 —— 两者只差「建 item 的那一步」。
//
// 为什么用 ABI 而不是 C++/WinRT：本机 Windows SDK 只带 ABI 头（winrt/windows.graphics.capture.h）
// 与 interop 头，没有 C++/WinRT 投影（winrt/Windows.Graphics.Capture.h）；ABI 调用同时也是
// 平台层该有的样子 —— 不引入 cppwinrt NuGet 依赖，只链 windowsapp.lib。
//
// 关键调用顺序（与 MS 文档一致，顺序错了会拿到全黑或 E_ILLEGAL_METHOD_CALL）：
//   1. RoInitialize(MULTITHREADED)         —— 一次，进程级
//   2. GraphicsCaptureSession::IsSupported —— 不支持直接 NotSupported，不要硬试
//   3. D3D11CreateDevice(BGRA_SUPPORT)     —— WGC 只吃 BGRA 表面，缺这个 flag 会在建池时失败
//   4. GraphicsCaptureItem 的 interop 工厂  —— CreateForMonitor / CreateForWindow
//   5. Direct3D11CaptureFramePool::CreateFreeThreaded + CreateCaptureSession
//   6. session->StartCapture()             —— 之后帧才会进池
//   7. TryGetNextFrame → surface → ID3D11Texture2D → CopyResource → Map（逐行按 stride 拷）
//
// 三个已知坑（都写进报告的失败原因栏）：
//   * 帧对象必须 Close，只 Release 不 Close 会让帧池一直满着，几帧之后再也拿不到新帧；
//   * 取消黄色边框（IsBorderRequired=false）在 Win11 上可能需要用户授权，失败要如实降级；
//   * 光标合成（IsCursorCaptureEnabled）就是「光标已在画面里」，上层不能再叠一个本地光标。

#include "win_internal.hpp"

#include <algorithm>
#include <string>
#include <vector>

// timeBeginPeriod：见 kSessionTimerPeriodMs 的说明（帧池轮询的粒度问题）。
#include <mmsystem.h>

#include "d3d_scale.hpp"
#include "win_probe_hooks.hpp"

namespace nycdesk {
namespace media {
namespace win {
namespace {

// WGC 帧池缓冲个数：3 是文档建议值（1 易丢帧，多了会积压 GPU 内存）。
constexpr INT32 kFramePoolBuffers = 3;

// 帧池轮询的睡眠粒度。
//
// 为什么要动进程计时器精度：为了等服务端出帧只能轮询（帧池的 FrameArrived 事件在 ABI 下要
// 自己实现一个 TypedEventHandler，本层刻意不引入），而 `Sleep(1)` 在默认精度下**实际睡
// 15.67ms**（本机实测 p50=15.67ms；timeBeginPeriod(1) 后 p50=2.00ms）。于是「等一帧」的
// 分辨率就是 15.7ms：帧在 15.7ms 网格之外到达时，要等到下一个网格才被看见 ——
// 实测三条 WGC 路径的帧间隔都精确落在 15.5~16ms 的整数倍上（32fps=2 格、21fps=3 格），
// 而同一台机器上不睡眠的 GDI 不是整数倍。60Hz 合成（16.67ms）与这个网格只差 1ms，
// 会把「每拍都能拿到」变成「每两拍拿到一次」的拍频。
// 代价：会话期间进程计时器精度被抬到 1ms（这是媒体管线的常规做法；会话结束即还原）。
constexpr UINT kSessionTimerPeriodMs = 1;

// WGC 窗口捕获目标（契约缺口的临时口子，见 win_capture_target.hpp）。
HWND g_target_window = nullptr;
// 最近一次会话的边框状态（探针/报告用；见 win_capture_target.hpp 的说明）。
bool g_border_required = false;

// HSTRING 的 RAII 包装：WindowsCreateString 的长度参数写错（多一位/少一位）会让
// RoGetActivationFactory 返回 REGDB_E_CLASSNOTREG —— 报错看起来像「系统没装 WGC」，
// 实际是自己把类名字符串截断了。这里一律用 wcslen 算长度。
class HStringRef {
 public:
  explicit HStringRef(const wchar_t* text) noexcept {
    if (text == nullptr) {
      return;
    }
    const std::size_t length = ::wcslen(text);
    if (length == 0) {
      return;
    }
    ok_ = SUCCEEDED(::WindowsCreateString(text, static_cast<UINT32>(length), &value_));
  }

  ~HStringRef() {
    if (value_ != nullptr) {
      ::WindowsDeleteString(value_);
    }
  }

  HStringRef(const HStringRef&) = delete;
  HStringRef& operator=(const HStringRef&) = delete;

  HSTRING get() const noexcept { return value_; }
  bool ok() const noexcept { return ok_; }

 private:
  HSTRING value_{nullptr};
  bool ok_{false};
};

// RoInitialize 只做一次；容错 RPC_E_CHANGED_MODE（宿主已按 STA 初始化过）。
void EnsureWinrtInitialized() noexcept {
  static const bool initialized = []() noexcept {
    const HRESULT hr = ::RoInitialize(RO_INIT_MULTITHREADED);
    return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
  }();
  (void)initialized;
}

template <typename Interface>
Status ActivationFactory(const wchar_t* class_name, ComPtr<Interface>& out) {
  EnsureWinrtInitialized();
  HStringRef name(class_name);
  if (!name.ok()) {
    ReportCaptureFailureStatus("winrt", class_name, Status::Internal);
    return Status::Internal;
  }
  Interface* raw = nullptr;
  const HRESULT hr = ::RoGetActivationFactory(name.get(), __uuidof(Interface), reinterpret_cast<void**>(&raw));
  if (FAILED(hr)) {
    // 这一步的原始码特别值钱：REGDB_E_CLASSNOTREG = 系统里根本没有这个 WinRT 类（老系统/精简版），
    // E_ACCESSDENIED = 会话或策略挡住了；两者都会被翻成 NotSupported，处置却完全不同。
    return CaptureFailureHr("winrt", class_name, hr);
  }
  out.Attach(raw);
  return Status::Ok;
}

// `IGraphicsCaptureSessionStatics::IsSupported()` 每调一次漏 1 个内核句柄。
// 实测（Win11 26200 + SDK 10.0.26100，同进程 40 次调用）：GetProcessHandleCount 286 → 326，严格 +1/次；
// 而「只取工厂不调 IsSupported」是 Δ0 —— 泄漏就在这次查询里，且拿不到可关闭的句柄。
// 它是「本机是否支持屏幕捕获」的常量查询，运行期不会变，所以整个进程只查一次：
// 代价是首次那 1 个句柄（无法避免），换来稳态 Δ0。
// 缓存的不只是结论，还有**原因**：只缓存 false 的话，报告里只能写「系统不支持屏幕捕获」，
// 而真实原因可能是「GraphicsCaptureSession 类没注册」（老系统）或「IsSupported 回答 false」
// （企业策略/精简版系统，这一路没有错误码）。两种原因的处置完全不同，日志必须分得开。
struct SupportProbe {
  bool supported{false};
  long hr{0};
  const wchar_t* stage{L"IsSupported"};
};

const SupportProbe& QuerySupportProbe() {
  static const SupportProbe probe = []() noexcept {
    SupportProbe result;
    ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSessionStatics> statics;
    if (!IsOk(ActivationFactory(L"Windows.Graphics.Capture.GraphicsCaptureSession", statics))) {
      // ActivationFactory 自己已经打过带 HRESULT 的行；这里只标「连查询都没做成」。
      result.stage = L"GraphicsCaptureSessionFactory";
      return result;
    }
    boolean value = 0;
    const HRESULT hr = statics->IsSupported(&value);
    if (FAILED(hr)) {
      result.hr = hr;
      return result;
    }
    // hr == 0：这一步没失败，是它**回答**了不支持（见 win_internal.hpp 的约定）。
    result.supported = value != 0;
    return result;
  }();
  return probe;
}

// WinRT 对象用的是 IClosable 而不是析构：会话/帧池/帧不 Close 就一直占着 GPU 资源。
void CloseObject(IUnknown* object) noexcept {
  if (object == nullptr) {
    return;
  }
  ComPtr<ABI::Windows::Foundation::IClosable> closable;
  if (SUCCEEDED(object->QueryInterface(IID_PPV_ARGS(closable.ReleaseAndGetAddressOf()))) && closable != nullptr) {
    const HRESULT hr = closable->Close();
    (void)hr;  // 已经关掉的对象再 Close 会返回错误，这里不需要区分
  }
}

std::wstring Lowercase(const std::wstring& text) {
  std::wstring result = text;
  for (auto& character : result) {
    character = static_cast<wchar_t>(::towlower(character));
  }
  return result;
}

struct TitleSearch {
  std::wstring needle;   // 已小写
  HWND exact{nullptr};
  HWND partial{nullptr};
};

BOOL CALLBACK FindByTitleProc(HWND window, LPARAM param) {
  auto* search = reinterpret_cast<TitleSearch*>(param);
  if (search == nullptr || ::IsWindowVisible(window) == FALSE) {
    return TRUE;
  }
  // 只要有 owner 的窗口基本是对话框/工具窗（Alt+Tab 里看不到），当成目标会抓到一个空壳。
  if (::GetWindow(window, GW_OWNER) != nullptr) {
    return TRUE;
  }
  wchar_t title[512] = {0};
  const int length = ::GetWindowTextW(window, title, static_cast<int>(std::size(title)));
  if (length <= 0) {
    return TRUE;
  }
  const std::wstring lowered = Lowercase(std::wstring(title, static_cast<std::size_t>(length)));
  if (lowered == search->needle) {
    search->exact = window;
    return FALSE;  // 精确命中，停止枚举
  }
  if (search->partial == nullptr && lowered.find(search->needle) != std::wstring::npos) {
    search->partial = window;
  }
  return TRUE;
}

}  // namespace

// ---------------------------------------------------------------------------
// 目标窗口注入
// ---------------------------------------------------------------------------
Status SetWgcWindowTarget(HWND window) noexcept {
  if (window == nullptr || ::IsWindow(window) == FALSE) {
    return Status::InvalidArgument;
  }
  g_target_window = window;
  return Status::Ok;
}

Status SetWgcWindowTargetByTitle(const wchar_t* title) noexcept {
  if (title == nullptr || title[0] == L'\0') {
    return Status::InvalidArgument;
  }
  TitleSearch search;
  search.needle = Lowercase(std::wstring(title));
  ::EnumWindows(&FindByTitleProc, reinterpret_cast<LPARAM>(&search));
  HWND found = (search.exact != nullptr) ? search.exact : search.partial;
  if (found == nullptr) {
    return Status::NotFound;
  }
  g_target_window = found;
  return Status::Ok;
}

void ClearWgcWindowTarget() noexcept { g_target_window = nullptr; }

HWND GetWgcWindowTarget() noexcept { return g_target_window; }

bool LastWgcSessionBorderRequired() noexcept { return g_border_required; }

// ---------------------------------------------------------------------------
// WgcCapture
// ---------------------------------------------------------------------------
// 裁剪/缩放的请求登记。真正的判定（region 是否落在帧内、视频处理器能不能用）都推到
// Acquire：只有那里知道这一帧的真实尺寸，而尺寸会随分辨率变化与帧池重建变化。
Status WgcCapture::SetCursorBaking(bool enabled) {
  // 会话对象不支持 session2 = 老系统：这条路径**没有**开关，必须如实回 NotSupported。
  // 上层据此保持烘焙并放弃光标通道（"两个光标"比"一个都没有"更糟，但"一个都没有"更糟得多）。
  ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession2> session2;
  if (FAILED(session_.As(&session2)) || session2 == nullptr) {
    return Status::NotSupported;
  }
  const HRESULT cursor_hr = session2->put_IsCursorCaptureEnabled(enabled ? 1 : 0);
  if (FAILED(cursor_hr)) {
    // 设不上就是没生效：cursor_baked_ 保持原值（它描述的是**真实**状态，不是请求）。
    ReportCaptureFailureHr(backend_name(), L"put_IsCursorCaptureEnabled", cursor_hr);
    return StatusFromHr(cursor_hr);
  }
  cursor_baked_ = enabled;
  return Status::Ok;
}

Status WgcCapture::SetFrameGeometry(const FrameGeometry& geometry) {
  if (gpu_scale_failed_) {
    // 已经判死（没有视频处理器 / BGRA 不能当输入输出）：不要再让上层抱着「它答应了」的
    // 期待，等到逐帧退化才发现。
    return Status::NotSupported;
  }
  if (geometry.out_width > 0xFFFF || geometry.out_height > 0xFFFF) {
    return Status::InvalidArgument;  // FrameBuffer 的宽高是 uint16，超了不能截断
  }
  if (geometry.out_width == 1 || geometry.out_height == 1) {
    return Status::InvalidArgument;  // 输出边长为 1 一定是上层算错了
  }
  geometry_ = geometry;
  if (geometry_.region.width == 0 || geometry_.region.height == 0) {
    geometry_.region = SourceRegion{};  // 0 = 整帧，Acquire 里按真实尺寸展开
  }
  return Status::Ok;
}

WgcCapture::WgcCapture(bool window_mode) noexcept : window_mode_(window_mode) {}

// 诊断行里的级别名：显示器级与窗口级的失败原因完全不同，日志里必须分得开。
const char* WgcCapture::backend_name() const noexcept {
  return window_mode_ ? "wgc_window" : "wgc_display";
}

WgcCapture::~WgcCapture() {
  Shutdown();
  ReleaseItem();
}

CaptureLevel WgcCapture::level() const noexcept {
  return window_mode_ ? CaptureLevel::WgcWindow : CaptureLevel::WgcDisplay;
}

Status WgcCapture::Init(const CaptureRequest& request) {
  // 重复 Init = 换目标/换分辨率，必须先把上一套会话彻底关掉，否则旧会话还在往旧帧池里推帧，
  // 新帧池永远等不到帧（表现为 Acquire 一直 Timeout）。
  Shutdown();

  display_id_ = request.display_id;

  // 1) 系统是否支持 WGC（企业策略/精简版系统上可能是 false —— 这时不要硬撑，直接换级）。
  //    走进程级缓存：IsSupported 每调一次漏一个句柄，见 QuerySupportProbe。
  const SupportProbe& support = QuerySupportProbe();
  if (!support.supported) {
    ReportCaptureFailureHr(backend_name(), support.stage, support.hr);
    return Status::NotSupported;
  }
  Status status = Status::Ok;

  // 2) 目标 item 与它所在的那块屏幕矩形。
  //    顺序不能反：WGC 的 D3D11 设备必须建在**目标输出所属适配器**上，而「哪块适配器」
  //    要先知道目标是哪块屏才知道（见第 3 步）。
  HWND window = nullptr;
  HMONITOR monitor = nullptr;
  RECT target_rect{};
  bool have_target_rect = false;
  if (window_mode_) {
    window = g_target_window;
    if (window == nullptr || ::IsWindow(window) == FALSE) {
      // 没有目标窗口就抓「自动挑一个」等于抓错东西，必须显式失败（契约缺口见头文件说明）。
      return Status::InvalidArgument;
    }
    // 窗口可能被拖到任意一块屏上：按它当前所在的那块屏找适配器（MONITOR_DEFAULTTONEAREST
    // 处理「窗口跨屏/刚被最小化」这类拿不到精确归属的情况）。
    RECT bounds{};
    if (::GetWindowRect(window, &bounds) != FALSE) {
      MONITORINFO info{};
      info.cbSize = sizeof(info);
      const HMONITOR owner = ::MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST);
      if (owner != nullptr && ::GetMonitorInfoW(owner, &info) != FALSE) {
        target_rect = info.rcMonitor;
        have_target_rect = true;
      }
    }
  } else {
    const std::vector<MonitorRecord> monitors = EnumerateMonitors();
    const MonitorRecord* target = FindMonitor(monitors, request.display_id);
    if (target == nullptr) {
      return Status::NotFound;
    }
    monitor = target->monitor;
    target_rect = target->rect;
    have_target_rect = true;
    // display_id 归一成实际 id：上层传 0（主屏）时，帧上要报真实 id，否则回传/坐标全乱。
    display_id_ = target->info.id;
  }

  // 3) GPU 设备：建在目标输出所属适配器上。
  //    WGC 的帧是 DWM 合成结果的共享纹理；设备建在另一块适配器上时，每一帧都要多走一次
  //    跨适配器拷贝，表现是「帧还在，但一直比 GDI 慢、还周期性超时」——这条从来不以错误形式出现。
  OutputAdapterRef adapter_ref;
  if (have_target_rect) {
    adapter_ref = FindOutputAdapter(target_rect);
  }
  Status device_status = CreateDeviceBundle(adapter_ref.adapter_index, &bundle_);
  if (!IsOk(device_status) && adapter_ref.adapter_index >= 0) {
    // 指定适配器建不出来（驱动/会话限制）就退回系统默认：跨适配器只是慢，整级失效是全黑。
    // 退回时清掉身份事实：expected_luid 留着会把「默认适配器恰好是它」误报成核对通过。
    ReportCaptureFailureStatus(backend_name(), L"CreateDeviceBundle(adapter)", device_status);
    adapter_ref = OutputAdapterRef{};
    device_status = CreateDeviceBundle(-1, &bundle_);
  }
  if (!IsOk(device_status)) {
    return CaptureFailureStatus(backend_name(), L"CreateDeviceBundle", device_status);
  }
  // 身份核对在设备建好之后：这里的 actual 是**真的**建出来的那块适配器，不是我们请求的那块。
  ReportCaptureAdapter(backend_name(), L"Adapter", adapter_ref, bundle_.adapter.Get());

  // item 复用（句柄泄漏 + 重建开销）：目标没变且系统没关掉它，就接着用同一个 item，
  // 只重建帧池与会话。切级（eg. WGC → GDI → WGC）因此不产生新的内核句柄。
  if (!ItemReusable(monitor, window)) {
    ReleaseItem();
    status = CreateItem(monitor, window);
    if (!IsOk(status)) {
      return status;
    }
  }

  // 4) 帧池 + 会话
  status = CreateSession(request.max_fps, request.allow_cursor);
  if (!IsOk(status)) {
    Shutdown();
    return status;
  }
  ReportCaptureReady(backend_name(), cursor_baked_);
  return Status::Ok;
}

bool WgcCapture::ItemReusable(HMONITOR monitor, HWND window) {
  if (item_ == nullptr) {
    return false;
  }
  // 目标必须一致：窗口级看 HWND，显示器级看 HMONITOR。
  if (window_mode_) {
    if (item_window_ != window || window == nullptr || ::IsWindow(window) == FALSE) {
      return false;
    }
  } else if (item_monitor_ != monitor || monitor == nullptr) {
    return false;
  }
  // 系统可能已经把 item 关掉（窗口销毁、显示器热插拔、受保护内容切换）：
  // 用 get_Size 探活，拿不到有效尺寸就当失效，重建。
  ABI::Windows::Graphics::SizeInt32 size{};
  if (FAILED(item_->get_Size(&size)) || size.Width <= 0 || size.Height <= 0) {
    return false;
  }
  return true;
}

void WgcCapture::ReleaseItem() noexcept {
  CloseObject(item_.Get());
  item_.Reset();
  item_monitor_ = nullptr;
  item_window_ = nullptr;
}

Status WgcCapture::CreateItem(HMONITOR monitor, HWND window) {
  using ABI::Windows::Graphics::Capture::IGraphicsCaptureItem;
  ComPtr<::IGraphicsCaptureItemInterop> interop;
  Status status = ActivationFactory(L"Windows.Graphics.Capture.GraphicsCaptureItem", interop);
  if (!IsOk(status)) {
    return CaptureFailureStatus(backend_name(), L"GraphicsCaptureItemInterop", status);
  }

  IGraphicsCaptureItem* raw = nullptr;
  HRESULT hr = E_FAIL;
  if (window != nullptr) {
    hr = interop->CreateForWindow(window, __uuidof(IGraphicsCaptureItem), reinterpret_cast<void**>(&raw));
  } else {
    hr = interop->CreateForMonitor(monitor, __uuidof(IGraphicsCaptureItem), reinterpret_cast<void**>(&raw));
  }
  if (FAILED(hr)) {
    ReportCaptureFailureHr(backend_name(), window != nullptr ? L"CreateForWindow" : L"CreateForMonitor", hr);
    return StatusFromHr(hr);
  }
  item_.Attach(raw);

  ABI::Windows::Graphics::SizeInt32 size{};
  const HRESULT size_hr = item_->get_Size(&size);
  if (FAILED(size_hr) || size.Width <= 0 || size.Height <= 0) {
    ReportCaptureFailureHr(backend_name(), L"GraphicsCaptureItem.get_Size", FAILED(size_hr) ? size_hr : 0);
    return Status::NotSupported;
  }
  item_monitor_ = (window == nullptr) ? monitor : nullptr;
  item_window_ = window;
  return Status::Ok;
}

Status WgcCapture::CreateSession(std::uint32_t max_fps, bool allow_cursor) {
  using ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool;
  using ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePoolStatics2;
  using ABI::Windows::Graphics::Capture::IGraphicsCaptureSession;
  using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;

  ABI::Windows::Graphics::SizeInt32 size{};
  const HRESULT item_size_hr = item_->get_Size(&size);
  if (FAILED(item_size_hr)) {
    ReportCaptureFailureHr(backend_name(), L"GraphicsCaptureItem.get_Size", item_size_hr);
    return Status::Internal;
  }

  // WinRT 侧的 IDirect3DDevice 只是 DXGI 设备的包装，帧池必须拿它而不是裸 ID3D11Device。
  ComPtr<IDXGIDevice> dxgi_device;
  HRESULT hr = bundle_.device.As(&dxgi_device);
  if (FAILED(hr)) {
    return CaptureFailureHr(backend_name(), L"ID3D11Device.QueryInterface", hr);
  }
  hr = ::CreateDirect3D11DeviceFromDXGIDevice(dxgi_device.Get(), dxgi_device_.ReleaseAndGetAddressOf());
  if (FAILED(hr)) {
    return CaptureFailureHr(backend_name(), L"CreateDirect3D11DeviceFromDXGIDevice", hr);
  }
  ComPtr<IDirect3DDevice> device_wrapper;
  hr = dxgi_device_.As(&device_wrapper);
  if (FAILED(hr)) {
    return CaptureFailureHr(backend_name(), L"IDirect3DDevice", hr);
  }

  ComPtr<IDirect3D11CaptureFramePoolStatics2> pool_statics;
  Status status = ActivationFactory(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool", pool_statics);
  if (!IsOk(status)) {
    return CaptureFailureStatus(backend_name(), L"Direct3D11CaptureFramePool", status);
  }

  IDirect3D11CaptureFramePool* pool = nullptr;
  hr = pool_statics->CreateFreeThreaded(
      device_wrapper.Get(), ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized,
      kFramePoolBuffers, size, &pool);
  if (FAILED(hr)) {
    return CaptureFailureHr(backend_name(), L"CreateFreeThreaded", hr);
  }
  pool_.Attach(pool);
  pool_size_ = SIZE{size.Width, size.Height};

  IGraphicsCaptureSession* session = nullptr;
  hr = pool_->CreateCaptureSession(item_.Get(), &session);
  if (FAILED(hr)) {
    ReportCaptureFailureHr(backend_name(), L"CreateCaptureSession", hr);
    pool_.Reset();
    return StatusFromHr(hr);
  }
  session_.Attach(session);

  // 光标：只有 IsCursorCaptureEnabled 真的设成 TRUE，帧里才有光标。
  // 拿不到 session2（老系统）就**降级**并且如实把 cursor_baked 报成 false，
  // 让上层去叠本地光标 —— 猜 true 的后果是远端看到两个光标。
  cursor_baked_ = false;
  if (allow_cursor) {
    ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession2> session2;
    if (SUCCEEDED(session_.As(&session2)) && session2 != nullptr) {
      const HRESULT cursor_hr = session2->put_IsCursorCaptureEnabled(1);
      if (SUCCEEDED(cursor_hr)) {
        cursor_baked_ = true;
      } else {
        // 拿得到 session2 但设不上：光标不会进画面。必须留下原因，不能只报 cursor_baked=0。
        // 这里**不能**直接 return CaptureFailureHr —— 光标失败不该让整条 WGC 会话失败。
        ReportCaptureFailureHr(backend_name(), L"put_IsCursorCaptureEnabled", cursor_hr);
      }
    } else {
      // 老系统没有 IGraphicsCaptureSession2：这条路径**画不了**光标，上层会叠本地光标。
      ReportCaptureFailureHr(backend_name(), L"IGraphicsCaptureSession2", E_NOINTERFACE);
    }
  } else {
    ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession2> session2;
    if (SUCCEEDED(session_.As(&session2)) && session2 != nullptr) {
      const HRESULT cursor_hr = session2->put_IsCursorCaptureEnabled(0);
      (void)cursor_hr;
    }
  }

  // 黄色边框：Win11 22H2 起可以关，但需要 GraphicsCaptureAccess 授权，失败不算错误。
  border_required_ = true;
  ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession3> session3;
  if (SUCCEEDED(session_.As(&session3)) && session3 != nullptr) {
    if (SUCCEEDED(session3->put_IsBorderRequired(0))) {
      border_required_ = false;
    }
  }
  g_border_required = border_required_;

  const HRESULT start_hr = session_->StartCapture();
  if (FAILED(start_hr)) {
    ReportCaptureFailureHr(backend_name(), L"StartCapture", start_hr);
    Shutdown();
    return StatusFromHr(start_hr);
  }
  started_ = true;

  // max_fps 在捕获层无法限速（WGC 由 DWM 合成节奏驱动）；真正的限帧在采集循环/编码器。
  // 这里只用它决定单帧等待预算（规则与单测在 common 的 capture_plan）。
  acquire_budget_us_ = FrameAcquireBudgetUs(max_fps);

  // 抬计时器精度必须放在会话真正起来之后：Init 失败时不留副作用（Shutdown 里成对还原）。
  if (!timer_resolution_raised_) {
    timer_resolution_raised_ = (::timeBeginPeriod(kSessionTimerPeriodMs) == TIMERR_NOERROR);
  }
  return Status::Ok;
}

Status WgcCapture::RecreatePool(SIZE size) {
  using ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;
  if (pool_ == nullptr || size.cx <= 0 || size.cy <= 0) {
    return Status::InvalidArgument;
  }
  ComPtr<IDirect3DDevice> device_wrapper;
  if (FAILED(dxgi_device_.As(&device_wrapper))) {
    return Status::Internal;
  }
  // 分辨率/窗口尺寸变了必须重建帧池，否则帧池还是旧尺寸，取到的帧会带着旧边界。
  const HRESULT hr = pool_->Recreate(
      device_wrapper.Get(), ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized,
      kFramePoolBuffers, ABI::Windows::Graphics::SizeInt32{size.cx, size.cy});
  if (FAILED(hr)) {
    ReportCaptureFailureHr(backend_name(), L"FramePool.Recreate", hr);
    access_lost_ = true;
    return StatusFromHr(hr);
  }
  pool_size_ = size;
  reader_.Reset();
  return Status::Ok;
}

Status WgcCapture::Acquire(FrameBuffer* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (!started_ || pool_ == nullptr) {
    return Status::NotFound;
  }
  if (access_lost_) {
    return Status::IoError;
  }

  const std::uint64_t entered_us = NowMicros();
  const std::uint64_t deadline = entered_us + acquire_budget_us_;
  for (;;) {
    ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> frame;
    while (frame == nullptr) {
      const HRESULT hr = pool_->TryGetNextFrame(frame.ReleaseAndGetAddressOf());
      if (FAILED(hr)) {
        ReportCaptureFailureHr(backend_name(), L"TryGetNextFrame", hr);
        access_lost_ = true;
        return StatusFromHr(hr);
      }
      if (frame != nullptr) {
        break;
      }
      if (NowMicros() >= deadline) {
        // 没有新帧：这是 NoFrame，不是错误（静态桌面 / 最小化窗口都会这样）。
        TraceCaptureFrame(backend_name(), "timeout", NowMicros() - entered_us, 0);
        return Status::Timeout;
      }
      ::Sleep(1);
    }

    // 池里还有更新的帧就换上来：TryGetNextFrame 给的是**池里最旧**的那一帧。上层按 max_fps
    // 一拍取一帧时，合成分辨率更高（60/144Hz）会让 3 个槽位一直满着，于是每一帧都是
    // 「3 帧之前」的内容（最多 50ms 的固定延迟）。旧的必须立刻 Close，漏一个槽位就会永久不更新。
    for (;;) {
      ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> newer;
      const HRESULT newer_hr = pool_->TryGetNextFrame(newer.ReleaseAndGetAddressOf());
      if (FAILED(newer_hr) || newer == nullptr) {
        break;
      }
      CloseObject(frame.Get());
      frame = std::move(newer);
    }

    // 尺寸变化：重建帧池，丢弃这一帧（它的内容是旧尺寸的），继续在预算内等新帧。
    ABI::Windows::Graphics::SizeInt32 content{};
    if (SUCCEEDED(frame->get_ContentSize(&content)) && content.Width > 0 && content.Height > 0 &&
        (content.Width != pool_size_.cx || content.Height != pool_size_.cy)) {
      CloseObject(frame.Get());
      const Status recreate = RecreatePool(SIZE{content.Width, content.Height});
      if (!IsOk(recreate)) {
        return recreate;
      }
      if (NowMicros() > deadline) {
        return Status::Timeout;
      }
      continue;
    }

    Status status = Status::Internal;
    const std::uint64_t read_start_us = NowMicros();
    do {
        ComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface> surface;
        HRESULT surface_hr = frame->get_Surface(surface.ReleaseAndGetAddressOf());
        if (FAILED(surface_hr)) {
          status = StatusFromHr(surface_hr);
          break;
        }
        ComPtr<DxgiInterfaceAccess> access;
        surface_hr = surface.As(&access);
        if (FAILED(surface_hr) || access == nullptr) {
          status = (FAILED(surface_hr)) ? StatusFromHr(surface_hr) : Status::NotSupported;
          break;
        }
        ComPtr<ID3D11Texture2D> texture;
        surface_hr = access->GetInterface(IID_PPV_ARGS(texture.ReleaseAndGetAddressOf()));
        if (FAILED(surface_hr) || texture == nullptr) {
          status = (FAILED(surface_hr)) ? StatusFromHr(surface_hr) : Status::NotSupported;
          break;
        }
        status = ReadWithGeometry(texture.Get());
      } while (false);

    const std::uint64_t read_us = NowMicros() - read_start_us;
    // 无论成败都必须 Close 这一帧：WGC 的帧池只有 3 个槽位，漏关 3 帧就永久收不到新帧。
    CloseObject(frame.Get());
    TraceCaptureFrame(backend_name(), IsOk(status) ? "frame" : "read_failed", read_start_us - entered_us, read_us);
    if (!IsOk(status)) {
      return status;
    }

    last_timestamp_us_ = NowMicros();
    FillFrameFromLayout(layout_, buffer_.data(), buffer_.size(), display_id_, last_timestamp_us_, cursor_baked_, out);
    return Status::Ok;
  }
}

// 三条读回路径，按 geometry_ 选（判定用的都是**这一帧**的真实尺寸，不是 Init 时的）：
//   * 整帧、不缩 —— 与改前逐字节相同；
//   * 只裁剪    —— CopySubresourceRegion 只读那一块（逐像素精确，1:1 模式靠它）；
//   * 要缩放    —— 视频处理器 Blt 到目标尺寸的纹理上再读回（省掉 CPU 的 HALFTONE）。
// 后两条都不可能「半成功」：做不到就整帧读回，并把 frame 的真实宽高如实交出去，上层据此
// 继续走自己的 FrameScaler —— 这也是 SetFrameGeometry 说「以 frame 宽高为准」的原因。
Status WgcCapture::ReadWithGeometry(ID3D11Texture2D* texture) {
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  const std::uint32_t width = desc.Width;
  const std::uint32_t height = desc.Height;

  SourceRegion region = geometry_.region;
  if (region.width == 0 || region.height == 0) {
    region = SourceRegion::Full(width, height);
  } else if (region.x >= width || region.y >= height || region.width > width - region.x ||
             region.height > height - region.y) {
    // 越界（分辨率刚变、region 还没来得及重算）：这一帧退回整帧。**不裁到帧内** ——
    // 那会让画面错位一格却看起来「正常」。
    region = SourceRegion::Full(width, height);
    geometry_ = FrameGeometry{};
  }
  const std::uint32_t out_width = geometry_.out_width != 0 ? geometry_.out_width : region.width;
  const std::uint32_t out_height = geometry_.out_height != 0 ? geometry_.out_height : region.height;

  const RECT box{static_cast<LONG>(region.x), static_cast<LONG>(region.y),
                 static_cast<LONG>(region.x + region.width), static_cast<LONG>(region.y + region.height)};

  if (out_width == region.width && out_height == region.height) {
    geometry_active_ = !region.IsFull(width, height);
    if (geometry_active_) {
      return reader_.ReadRegion(bundle_.device.Get(), bundle_.context.Get(), texture, box, &buffer_, &layout_);
    }
    return reader_.Read(bundle_.device.Get(), bundle_.context.Get(), texture, &buffer_, &layout_);
  }

  if (gpu_scale_failed_) {
    geometry_active_ = false;
    return reader_.Read(bundle_.device.Get(), bundle_.context.Get(), texture, &buffer_, &layout_);
  }
  if (gpu_ == nullptr) {
    gpu_ = std::make_unique<D3dFrameDownscaler>();
  }
  ComPtr<ID3D11Texture2D> scaled;
  Status gpu_status = gpu_->Scale(bundle_.device.Get(), bundle_.context.Get(), texture, box, out_width,
                                  out_height, scaled.GetAddressOf());
  if (IsOk(gpu_status)) {
    gpu_status = scaled_reader_.Read(bundle_.device.Get(), bundle_.context.Get(), scaled.Get(), &buffer_,
                                     &layout_);
    if (IsOk(gpu_status)) {
      geometry_active_ = true;
      if (!gpu_scale_reported_) {
        gpu_scale_reported_ = true;
        // 一行「这条快路真的在跑」：只打失败行的话，「GPU 缩放在工作」与「根本没请求」
        // 在日志里长得一模一样（CREW 的「好东西必须存在」判据）。
        std::fprintf(stderr, "capture_diag backend=%s stage=gpu_scale status=ready src=%ux%u out=%ux%u\n",
                     backend_name(), width, height, out_width, out_height);
        std::fflush(stderr);
      }
      return Status::Ok;
    }
  }
  // 视频处理器不可用（NotSupported）是设备的属性，判死一次就别再试；其余（驱动抖动、
  // 表面失效）只让这一帧走 CPU 路径，下一帧照常试。
  if (gpu_status == Status::NotSupported && !gpu_scale_failed_) {
    gpu_scale_failed_ = true;
    ReportCaptureFailureStatus(backend_name(), L"gpu_scale", gpu_status);
    gpu_.reset();
  }
  geometry_active_ = false;
  return reader_.Read(bundle_.device.Get(), bundle_.context.Get(), texture, &buffer_, &layout_);
}

void WgcCapture::Release(FrameBuffer* frame) {
  // 帧缓冲是后端自己的 vector，Release 只表示「上层用完了」，不释放内存（复用以避免每帧分配）。
  if (frame != nullptr) {
    frame->size = 0;
  }
}

std::vector<DisplayInfo> WgcCapture::EnumerateDisplays() const { return ToDisplayInfos(EnumerateMonitors()); }

void WgcCapture::Shutdown() {
  // 顺序：会话 → 帧池 → 设备。**item 故意保留**：它每建一次就漏 1 个内核句柄且 Close 不归还，
  // 而 Shutdown/Init 会被阶梯反复调用。item 的释放放在 ReleaseItem()（换目标时与析构时），
  // 句柄数因此在稳态下不再增长（回归：win_capture_probe --handle-test）。
  CloseObject(session_.Get());
  CloseObject(pool_.Get());
  session_.Reset();
  pool_.Reset();
  dxgi_device_.Reset();
  bundle_.Reset();
  reader_.Reset();
  scaled_reader_.Reset();
  if (gpu_ != nullptr) {
    gpu_->Reset();
    gpu_.reset();
  }
  buffer_.clear();
  buffer_.shrink_to_fit();
  layout_ = FrameLayout{};
  geometry_ = FrameGeometry{};
  geometry_active_ = false;
  gpu_scale_failed_ = false;
  gpu_scale_reported_ = false;
  pool_size_ = SIZE{0, 0};
  started_ = false;
  cursor_baked_ = false;
  border_required_ = false;
  access_lost_ = false;
  // 精度必须成对还原：抬着 1ms 全局计时器会一直阻止系统进低功耗状态。
  if (timer_resolution_raised_) {
    ::timeEndPeriod(kSessionTimerPeriodMs);
    timer_resolution_raised_ = false;
  }
}

}  // namespace win
}  // namespace media
}  // namespace nycdesk
