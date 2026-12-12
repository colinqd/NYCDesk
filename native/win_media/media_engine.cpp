// 平台层唯一导出符号 CreateMediaEngine 的实现，以及它依赖的 GPU/时间基础设施。
//
// 分层约定（别把决策搬进来）：
//   * 「该用哪一级捕获」由 native/common/capture_ladder.cpp 决定，本层只执行
//     `capture().Init(request{preferred=…})` 这个动作，并把失败原因如实返回；
//   * 「这一帧是不是黑」由 native/common/black_frame.cpp 判定，本层只交原始像素；
//   * 「多屏坐标怎么换算」由 native/common/display_map.cpp 负责，本层只报显示器数据。
// 本文件里出现任何一条上述逻辑，都是边界违规（tools/ci/boundary_check.py 零容忍）。
//
// 为什么 SwitchableCapture 用「重复 Init」而不是「NextLevel()」：冻结契约的
// CaptureBackend 没有 next/switch 方法，只有 Init(CaptureRequest)。所以切级 = 用新的
// preferred 再 Init 一次。这样阶梯的决策（8 帧黑/1.5s 防抖/500ms 失败冷却）全部留在
// common，平台层没有任何状态机 —— 也不会出现「平台自己降级、上层不知道」的静默行为。

#include "win_internal.hpp"

#include <array>
#include <cstdio>
#include <new>
#include <optional>

#include "frame_scaler_gdi.hpp"
#include "session_wakelock.hpp"

namespace nycdesk {
namespace media {
namespace win {
namespace {

// fps 统计窗口：最近 1 秒内成功取帧的次数。
constexpr std::uint64_t kFpsWindowUs = 1'000'000;
constexpr std::size_t kFpsRingSize = 120;  // 120 帧 > 1s@60fps，够覆盖窗口

}  // namespace

// ---------------------------------------------------------------------------
// 错误码翻译
// ---------------------------------------------------------------------------
Status StatusFromHr(long hr) noexcept {
  if (hr >= 0) {
    return Status::Ok;
  }
  if (hr == E_INVALIDARG || hr == E_POINTER || hr == E_HANDLE) {
    return Status::InvalidArgument;
  }
  if (hr == DXGI_ERROR_WAIT_TIMEOUT || hr == HRESULT_FROM_WIN32(ERROR_TIMEOUT) || hr == static_cast<long>(WAIT_TIMEOUT)) {
    return Status::Timeout;
  }
  if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
    // ACCESS_LOST：复制会话失效（切分辨率/全屏/插拔/安全桌面），INVALID_CALL：状态机用错
    // （漏 ReleaseFrame）。两者都不是「配置错」，重试同一级不会好 → IoError。
    return Status::IoError;
  }
  if (hr == DXGI_ERROR_NOT_FOUND || hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
    return Status::NotFound;
  }
  if (hr == E_NOTIMPL || hr == E_NOINTERFACE || hr == REGDB_E_CLASSNOTREG ||
      hr == CLASS_E_CLASSNOTAVAILABLE || hr == DXGI_ERROR_UNSUPPORTED ||
      hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE || hr == E_ACCESSDENIED) {
    // E_ACCESSDENIED 归到 NotSupported 是有意的：DXGI 复制被「4 个会话上限」或
    // Session 0 挡住时，唯一有意义的动作是换一条捕获路径，而不是当成内部 bug 重试。
    return Status::NotSupported;
  }
  if (hr == E_OUTOFMEMORY || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
    return Status::Internal;
  }
  return Status::Internal;
}

namespace {
// 进程级单槽：只保留**最近一次**失败。多线程覆盖是可以接受的语义（诊断用），
// 要的是「这台机器上这一步为什么失败」，不是可追溯的错误日志。
const wchar_t* g_last_stage = L"";
long g_last_hresult = 0;
}  // namespace

void NoteCaptureError(const wchar_t* stage, long hr) noexcept {
  g_last_stage = (stage != nullptr) ? stage : L"";
  g_last_hresult = hr;
}

// 捕获诊断行：固定形状 `capture_diag backend=<级> stage=<调用> hr=|status= ...`。
//
// 为什么这三行必须打：宿主只报 capture_level=<级>（结果），阶梯只报 Status（抽象值）。
// 「NotSupported」同时覆盖企业策略禁用 WGC、跨适配器、锁定会话、复制会话被占满四种情况，
// 而它们的处置完全不同 —— 没有原始 HRESULT 与失败调用名，报告里就只能写「WGC 不可用」，
// 那是一句不可复核的话。用 stderr 而不是日志框架：平台层不认识会话层的事件总线。
void ReportCaptureFailureHr(const char* backend, const wchar_t* stage, long hr) noexcept {
  NoteCaptureError(stage, hr);
  char text[16];
  std::fprintf(stderr, "capture_diag backend=%s stage=%ls hr=%s\n", (backend != nullptr) ? backend : "?",
               (stage != nullptr) ? stage : L"", HrText(hr, text, sizeof(text)));
  std::fflush(stderr);
}

void ReportCaptureFailureStatus(const char* backend, const wchar_t* stage, Status status) noexcept {
  // 没有 HRESULT 的失败（D3D 设备创建失败、显示器找不到）：如实打 Status 名，
  // 不要为了「格式统一」编一个 HRESULT 出来。
  std::fprintf(stderr, "capture_diag backend=%s stage=%ls status=%s\n", (backend != nullptr) ? backend : "?",
               (stage != nullptr) ? stage : L"", StatusName(status));
  std::fflush(stderr);
}

void ReportCaptureReady(const char* backend, bool cursor_baked) noexcept {
  // 成功也要一行：没有它就无法排除「这一级压根没被尝试过」，
  // 而「降级到 GDI」与「只有 GDI」在只打失败行时看起来一模一样。
  std::fprintf(stderr, "capture_diag backend=%s stage=ready cursor_baked=%d\n",
               (backend != nullptr) ? backend : "?", cursor_baked ? 1 : 0);
  std::fflush(stderr);
}

const wchar_t* LastCaptureStage() noexcept { return g_last_stage; }

long LastCaptureHresult() noexcept { return g_last_hresult; }

bool CaptureTraceEnabled() noexcept {
  // 只读一次：GetEnvironmentVariable 每次调用都进内核，逐帧问一遍没有意义。
  static const bool enabled = []() noexcept {
    char value[8] = {0};
    const DWORD length = ::GetEnvironmentVariableA("NYCDESK_CAPTURE_TRACE", value, sizeof(value));
    return length > 0 && value[0] != '0';
  }();
  return enabled;
}

void TraceCaptureFrame(const char* backend, const char* outcome, std::uint64_t wait_us,
                       std::uint64_t copy_us) noexcept {
  if (!CaptureTraceEnabled()) {
    return;
  }
  // t= 是行内的单调时钟（微秒），分析脚本靠它对时间轴；wait/copy 分开记，见头文件里的说明。
  std::fprintf(stderr, "capture_frame backend=%s outcome=%s t=%llu wait_us=%llu copy_us=%llu\n",
               (backend != nullptr) ? backend : "?", (outcome != nullptr) ? outcome : "?",
               static_cast<unsigned long long>(NowMicros()), static_cast<unsigned long long>(wait_us),
               static_cast<unsigned long long>(copy_us));
}

Status CaptureFailureHr(const char* backend, const wchar_t* stage, long hr) noexcept {
  ReportCaptureFailureHr(backend, stage, hr);
  return StatusFromHr(hr);
}

Status CaptureFailureStatus(const char* backend, const wchar_t* stage, Status status) noexcept {
  ReportCaptureFailureStatus(backend, stage, status);
  return status;
}

const char* HrText(long hr, char* buffer, std::size_t capacity) noexcept {
  if (buffer == nullptr || capacity == 0) {
    return "";
  }
  std::snprintf(buffer, capacity, "0x%08lX", static_cast<unsigned long>(hr));
  return buffer;
}

std::uint64_t NowMicros() noexcept {
  static const double ticks_per_micro = []() noexcept {
    LARGE_INTEGER frequency{};
    if (::QueryPerformanceFrequency(&frequency) == FALSE || frequency.QuadPart <= 0) {
      return 1.0;  // 理论上不会发生；退化成「计数当微秒」，只影响精度不影响正确性
    }
    return static_cast<double>(frequency.QuadPart) / 1'000'000.0;
  }();

  LARGE_INTEGER counter{};
  if (::QueryPerformanceCounter(&counter) == FALSE) {
    return 0;
  }
  return static_cast<std::uint64_t>(static_cast<double>(counter.QuadPart) / ticks_per_micro);
}

// ---------------------------------------------------------------------------
// 设备
// ---------------------------------------------------------------------------
void DeviceBundle::Reset() noexcept {
  adapter.Reset();
  context.Reset();
  device.Reset();
  feature_level = D3D_FEATURE_LEVEL_11_0;
}

Status CreateDeviceBundle(int adapter_index, DeviceBundle* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  out->Reset();

  // BGRA_SUPPORT 不是可选项：WGC 的帧池只接受 B8G8R8A8UIntNormalized 表面，
  // 少了这个 flag 会在 CreateFreeThreaded 时失败（错误码还停在 E_INVALIDARG 上）。
  const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};

  ComPtr<IDXGIAdapter1> adapter;
  if (adapter_index >= 0) {
    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = ::CreateDXGIFactory1(IID_PPV_ARGS(factory.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) {
      return StatusFromHr(hr);
    }
    hr = factory->EnumAdapters1(static_cast<UINT>(adapter_index), adapter.ReleaseAndGetAddressOf());
    if (FAILED(hr)) {
      return StatusFromHr(hr);
    }
  }

  // 指定了适配器时 driver_type 必须是 UNKNOWN：传 HARDWARE 再带 adapter 会返回
  // E_INVALIDARG（文档里有写，但错误信息完全不提这个原因）。
  const D3D_DRIVER_TYPE driver = (adapter != nullptr) ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE;

  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;
  HRESULT hr = ::D3D11CreateDevice(adapter.Get(), driver, nullptr, flags, levels,
                                   static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                                   device.ReleaseAndGetAddressOf(), &feature_level,
                                   context.ReleaseAndGetAddressOf());
  if (FAILED(hr) && adapter == nullptr) {
    // 无 GPU / 驱动异常时退 WARP：软件光栅化能出图，只是慢。
    // 这是「有画面」与「完全没画面」的差别，对兜底路径有意义。
    hr = ::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels,
                             static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                             device.ReleaseAndGetAddressOf(), &feature_level,
                             context.ReleaseAndGetAddressOf());
  }
  if (FAILED(hr) || device == nullptr || context == nullptr) {
    return (FAILED(hr)) ? StatusFromHr(hr) : Status::Internal;
  }

  if (adapter == nullptr) {
    // 没指定适配器时把设备实际用的那块取回来：DXGI 复制与显示器配额都按适配器分。
    ComPtr<IDXGIDevice> dxgi_device;
    ComPtr<IDXGIAdapter> parent;
    if (SUCCEEDED(device.As(&dxgi_device)) && SUCCEEDED(dxgi_device->GetAdapter(parent.ReleaseAndGetAddressOf()))) {
      parent.As(&adapter);
    }
  }

  out->device = std::move(device);
  out->context = std::move(context);
  out->adapter = std::move(adapter);
  out->feature_level = feature_level;
  return Status::Ok;
}

// ---------------------------------------------------------------------------
// 输出 → 适配器
// ---------------------------------------------------------------------------
namespace {

// 适配器名（只给诊断行用）。GetDesc1 给的是宽字符描述，日志里要能 grep，
// 所以统一转成 UTF-8 的窄字符串；取不到名字时留空而不是编一个 "adapter0"。
void FormatAdapterName(IDXGIAdapter1* adapter, char* buffer, std::size_t capacity) noexcept {
  if (buffer == nullptr || capacity == 0) {
    return;
  }
  buffer[0] = '\0';
  if (adapter == nullptr) {
    return;
  }
  DXGI_ADAPTER_DESC1 desc{};
  if (FAILED(adapter->GetDesc1(&desc))) {
    return;
  }
  ::WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, buffer, static_cast<int>(capacity), nullptr, nullptr);
}

// 枚举所有「挂在桌面上」的输出，连同每块输出的**父适配器 LUID** 与适配器表。
// 不挂桌面的输出（虚拟显示器驱动的空槽位）要排除：它们的矩形是 0×0，混进来只会让
// 「完全一致」的匹配多几个假候选。
//
// 父适配器 LUID 是这条链上唯一能回答「这块屏到底归谁」的事实：adapter_pos 只是枚举序，
// 而混合显卡机器上两者可以不是同一件事（见 capture_plan.hpp 的 PickCaptureAdapter）。
std::vector<OutputRect> EnumerateOutputRects(std::vector<AdapterRecord>* adapters_out) {
  std::vector<OutputRect> outputs;
  if (adapters_out != nullptr) {
    adapters_out->clear();
  }
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(::CreateDXGIFactory1(IID_PPV_ARGS(factory.ReleaseAndGetAddressOf())))) {
    return outputs;
  }
  for (UINT adapter_pos = 0;; ++adapter_pos) {
    ComPtr<IDXGIAdapter1> adapter;
    if (factory->EnumAdapters1(adapter_pos, adapter.ReleaseAndGetAddressOf()) == DXGI_ERROR_NOT_FOUND) {
      break;
    }
    if (adapter == nullptr) {
      continue;
    }
    if (adapters_out != nullptr) {
      DXGI_ADAPTER_DESC1 adapter_desc{};
      AdapterRecord record;
      record.index = static_cast<int>(adapter_pos);
      if (SUCCEEDED(adapter->GetDesc1(&adapter_desc))) {
        record.luid = PackLuid(adapter_desc.AdapterLuid);
      }
      adapters_out->push_back(record);
    }
    for (UINT output_pos = 0;; ++output_pos) {
      ComPtr<IDXGIOutput> output;
      if (adapter->EnumOutputs(output_pos, output.ReleaseAndGetAddressOf()) == DXGI_ERROR_NOT_FOUND) {
        break;
      }
      DXGI_OUTPUT_DESC desc{};
      if (FAILED(output->GetDesc(&desc)) || desc.AttachedToDesktop == FALSE) {
        continue;
      }
      OutputRect record;
      record.adapter_index = static_cast<int>(adapter_pos);
      record.output_index = output_pos;
      record.left = desc.DesktopCoordinates.left;
      record.top = desc.DesktopCoordinates.top;
      record.right = desc.DesktopCoordinates.right;
      record.bottom = desc.DesktopCoordinates.bottom;
      ComPtr<IDXGIAdapter> parent;
      DXGI_ADAPTER_DESC parent_desc{};
      if (SUCCEEDED(output->GetParent(IID_PPV_ARGS(parent.ReleaseAndGetAddressOf()))) &&
          parent != nullptr && SUCCEEDED(parent->GetDesc(&parent_desc))) {
        record.owner_luid = PackLuid(parent_desc.AdapterLuid);
      }
      outputs.push_back(record);
    }
  }
  return outputs;
}

}  // namespace

OutputAdapterRef FindOutputAdapter(const RECT& rect) noexcept {
  std::vector<AdapterRecord> adapters;
  const std::vector<OutputRect> outputs = EnumerateOutputRects(&adapters);
  const AdapterPick pick = PickCaptureAdapter(outputs.data(), outputs.size(), adapters.data(),
                                              adapters.size(), rect.left, rect.top, rect.right,
                                              rect.bottom);
  OutputAdapterRef result;
  result.adapter_index = pick.adapter_index;
  result.output_index = pick.output_index;
  result.matches = pick.matches;
  result.owner_verified = pick.owner_verified;
  result.reported_adapter_index = pick.reported_adapter_index;
  for (const AdapterRecord& adapter : adapters) {
    if (adapter.index == pick.adapter_index) {
      result.expected_luid = adapter.luid;
      break;
    }
  }
  return result;
}

void ReportCaptureAdapter(const char* backend, const wchar_t* stage, const OutputAdapterRef& ref,
                          IDXGIAdapter1* actual) noexcept {
  const wchar_t* where = (stage != nullptr) ? stage : L"Adapter";
  char name[128] = {0};
  FormatAdapterName(actual, name, sizeof(name));
  DXGI_ADAPTER_DESC1 desc{};
  if (actual != nullptr && SUCCEEDED(actual->GetDesc1(&desc))) {
    const std::uint64_t actual_luid = PackLuid(desc.AdapterLuid);
    std::fprintf(stderr,
                 "capture_diag backend=%s stage=%ls requested=%d adapter=\"%s\" vendor=0x%04X device=0x%04X"
                 " verified=%d matches=%u reported=%d\n",
                 (backend != nullptr) ? backend : "?", where, ref.adapter_index, name,
                 static_cast<unsigned>(desc.VendorId), static_cast<unsigned>(desc.DeviceId),
                 ref.owner_verified ? 1 : 0, ref.matches, ref.reported_adapter_index);
    // 设备不在被采集输出所属的适配器上：这是**慢而无声**的那一类故障（每帧多一次跨适配器
    // 拷贝；DXGI 复制直接 UNSUPPORTED），所以单独一行说清楚，别让它藏在上一行的字段里。
    if (ref.expected_luid != 0 && actual_luid != ref.expected_luid) {
      std::fprintf(stderr,
                   "capture_diag backend=%s stage=%ls cross_adapter=1 expected_luid=%016llX "
                   "device_luid=%016llX\n",
                   (backend != nullptr) ? backend : "?", where,
                   static_cast<unsigned long long>(ref.expected_luid),
                   static_cast<unsigned long long>(actual_luid));
    }
  } else {
    // 设备拿不到父适配器（理论上不该发生）：如实说「不知道」，不要伪造一个下标。
    std::fprintf(stderr,
                 "capture_diag backend=%s stage=%ls requested=%d adapter=unknown verified=%d matches=%u"
                 " reported=%d\n",
                 (backend != nullptr) ? backend : "?", where, ref.adapter_index,
                 ref.owner_verified ? 1 : 0, ref.matches, ref.reported_adapter_index);
  }
  std::fflush(stderr);
}

// ---------------------------------------------------------------------------
// GPU 纹理 → CPU 缓冲
// ---------------------------------------------------------------------------
void StagingReader::Reset() noexcept {
  staging_.Reset();
  staging_width_ = 0;
  staging_height_ = 0;
  staging_format_ = DXGI_FORMAT_UNKNOWN;
}

Status StagingReader::EnsureStaging(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& source_desc) {
  if (device == nullptr) {
    return Status::InvalidArgument;
  }
  if (staging_ != nullptr && staging_width_ == source_desc.Width && staging_height_ == source_desc.Height &&
      staging_format_ == source_desc.Format) {
    return Status::Ok;  // 复用：每帧重建 staging 会持续吃掉 GPU 内存并引入分配抖动
  }

  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = source_desc.Width;
  desc.Height = source_desc.Height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = source_desc.Format;
  desc.SampleDesc.Count = 1;
  desc.SampleDesc.Quality = 0;
  desc.Usage = D3D11_USAGE_STAGING;  // 只有 STAGING 允许 CPU 读
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;

  ComPtr<ID3D11Texture2D> staging;
  const HRESULT hr = device->CreateTexture2D(&desc, nullptr, staging.ReleaseAndGetAddressOf());
  if (FAILED(hr) || staging == nullptr) {
    return (FAILED(hr)) ? StatusFromHr(hr) : Status::Internal;
  }

  staging_ = std::move(staging);
  staging_width_ = source_desc.Width;
  staging_height_ = source_desc.Height;
  staging_format_ = source_desc.Format;
  return Status::Ok;
}

Status StagingReader::Read(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source,
                           std::vector<std::uint8_t>* buffer, FrameLayout* layout) {
  if (device == nullptr || context == nullptr || source == nullptr || buffer == nullptr || layout == nullptr) {
    return Status::InvalidArgument;
  }

  D3D11_TEXTURE2D_DESC desc{};
  source->GetDesc(&desc);
  if (desc.Width == 0 || desc.Height == 0) {
    return Status::InvalidArgument;
  }
  if (desc.Width > 0xFFFFu || desc.Height > 0xFFFFu) {
    // FrameBuffer 的宽高是 uint16；超了不截断（截断会得到一个「看起来正常」的错画面）。
    return Status::NotSupported;
  }
  if (desc.SampleDesc.Count != 1) {
    return Status::NotSupported;  // 多重采样的表面不能 CopyResource 到 STAGING
  }

  switch (desc.Format) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      break;
    default:
      // HDR 桌面（R10G10B10A2 / R16G16B16A16_FLOAT）走到这里。返回 NotSupported 并让上层
      // 换路径，比按 8 位截断通道强 —— 后者出来的画面「有内容、颜色也差不多」，
      // 只会让「颜色发暗」这种问题永远挂在那儿没人认领。
      return Status::NotSupported;
  }

  const Status staging_status = EnsureStaging(device, desc);
  if (!IsOk(staging_status)) {
    return staging_status;
  }

  context->CopyResource(staging_.Get(), source);
  return CopyOut(context, desc.Width, desc.Height, buffer, layout);
}

// 只拷 region 这一块（见头文件里的理由：1:1 裁剪必须逐像素精确，不走视频处理器）。
Status StagingReader::ReadRegion(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source,
                                 const RECT& region, std::vector<std::uint8_t>* buffer, FrameLayout* layout) {
  if (device == nullptr || context == nullptr || source == nullptr || buffer == nullptr || layout == nullptr) {
    return Status::InvalidArgument;
  }
  D3D11_TEXTURE2D_DESC desc{};
  source->GetDesc(&desc);
  if (region.left < 0 || region.top < 0 || region.right <= region.left || region.bottom <= region.top ||
      static_cast<UINT>(region.right) > desc.Width || static_cast<UINT>(region.bottom) > desc.Height) {
    // 越界不裁到帧内：调用方按 region 算尺寸与 ack，少一列会让 1:1 比对整体错位。
    return Status::InvalidArgument;
  }
  const std::uint32_t width = static_cast<std::uint32_t>(region.right - region.left);
  const std::uint32_t height = static_cast<std::uint32_t>(region.bottom - region.top);
  if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
    return Status::NotSupported;  // 与 Read 同一口径：HDR 桌面不在这里截断通道
  }

  D3D11_TEXTURE2D_DESC region_desc = desc;
  region_desc.Width = width;
  region_desc.Height = height;
  region_desc.MipLevels = 1;
  region_desc.ArraySize = 1;
  const Status staging_status = EnsureStaging(device, region_desc);
  if (!IsOk(staging_status)) {
    return staging_status;
  }

  const D3D11_BOX box{static_cast<UINT>(region.left), static_cast<UINT>(region.top), 0,
                      static_cast<UINT>(region.right), static_cast<UINT>(region.bottom), 1};
  context->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, source, 0, &box);
  return CopyOut(context, width, height, buffer, layout);
}

Status StagingReader::CopyOut(ID3D11DeviceContext* context, std::uint32_t width, std::uint32_t height,
                              std::vector<std::uint8_t>* buffer, FrameLayout* layout) {
  // Map 是这条链上**唯一按定义等待**的调用：flags=0 时它一直等到 GPU 把 CopyResource 做完，
  // 没有任何上界。而它每取一帧都走一次（WGC 30fps 下每秒 30 次）。
  //
  // 为什么必须改成有界（NYCD-134）：会话主循环、读 socket、发心跳都在同一条线程上，
  // 这里等多久，整个进程就停多久 —— 用户看到的是「卡住几秒」。D3D11_MAP_FLAG_DO_NOT_WAIT
  // 让资源没就绪时立刻返回 DXGI_ERROR_WAS_STILL_DRAWING，于是"等多久"变成我们自己的
  // 截止时间（100ms：正常一次 1080p CopyResource 是毫秒级，100ms 已经是两百倍的余量）。
  constexpr std::uint64_t kGpuReadDeadlineUs = 100'000;
  const std::uint64_t deadline_us = NowMicros() + kGpuReadDeadlineUs;
  D3D11_MAPPED_SUBRESOURCE mapped{};
  HRESULT map_hr = context->Map(staging_.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT,
                                &mapped);
  while (map_hr == DXGI_ERROR_WAS_STILL_DRAWING) {
    if (NowMicros() >= deadline_us) {
      // 放弃这张 staging：它的拷贝还在 GPU 队列里，下一帧复用它就会读到半张图 ——
      // 那张图尺寸对、内容也对，只有一条带子是旧的，是最难认的一类画面故障。
      Reset();
      // Busy = 「这一拍没拿到，稍后重试」，不是 IoError：链路与设备都还活着，
      // 只是这一级的调用卡住了。会话层据此降档（capture_fallback from=<level>）。
      return Status::Busy;
    }
    ::Sleep(1);
    map_hr = context->Map(staging_.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  }
  if (FAILED(map_hr)) {
    return StatusFromHr(map_hr);
  }

  // 逐行拷贝：GPU 的 RowPitch 通常大于「宽×4」（对齐到 256 字节），整块 memcpy 会把
  // 行尾填充当像素，画面表现为每行尾部在下一行开头「斜切」。
  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4u;
  const std::size_t total_bytes = row_bytes * static_cast<std::size_t>(height);
  buffer->resize(total_bytes);

  const auto* source_bytes = static_cast<const std::uint8_t*>(mapped.pData);
  for (std::uint32_t row = 0; row < height; ++row) {
    std::memcpy(buffer->data() + (static_cast<std::size_t>(row) * row_bytes),
                source_bytes + (static_cast<std::size_t>(row) * mapped.RowPitch), row_bytes);
  }
  context->Unmap(staging_.Get(), 0);

  layout->width = static_cast<std::uint16_t>(width);
  layout->height = static_cast<std::uint16_t>(height);
  layout->stride = static_cast<std::uint32_t>(row_bytes);
  layout->size = total_bytes;
  layout->format = PixelFmt::BGRA8;  // 两条读回路径都只接受 BGRA8（上面各自挡掉了其余格式）
  return Status::Ok;
}

// ---------------------------------------------------------------------------
// 可切级的捕获门面
// ---------------------------------------------------------------------------
namespace {

class SwitchableCapture final : public CaptureBackend {
 public:
  SwitchableCapture() = default;
  ~SwitchableCapture() override { Shutdown(); }

  SwitchableCapture(const SwitchableCapture&) = delete;
  SwitchableCapture& operator=(const SwitchableCapture&) = delete;

  CaptureLevel level() const noexcept override {
    if (active_ != nullptr) {
      return active_->level();
    }
    // 还没成功切过去时，报「正在尝试的级别」而不是含糊的默认值：
    // Stats().level 是回退阶梯的观测点，报错一级会让报告里的切换记录对不上。
    return requested_;
  }

  Status Init(const CaptureRequest& request) override {
    CaptureBackend* backend = BackendFor(request.preferred);
    if (backend == nullptr) {
      return Status::InvalidArgument;
    }
    CaptureBackend* previous = active_;
    requested_ = request.preferred;

    const Status status = backend->Init(request);
    // 切到别的级别时，旧后端必须关掉：两条捕获同时跑会让 GPU 上出现两份复制会话，
    // 而 DXGI 的会话上限是 4 个 —— 多切几次就把自己锁死在「ACCESS_LOST」里。
    if (previous != nullptr && previous != backend) {
      previous->Shutdown();
    }
    if (IsOk(status)) {
      active_ = backend;
    } else {
      active_ = nullptr;
    }
    return status;
  }

  Status Acquire(FrameBuffer* out) override {
    if (active_ == nullptr) {
      return Status::NotFound;  // 没有任何后端 Init 成功过
    }
    return active_->Acquire(out);
  }

  void Release(FrameBuffer* frame) override {
    if (active_ != nullptr) {
      active_->Release(frame);
    }
  }

  // 几何请求必须跟着**当前**后端走：切级（WGC → GDI）之后旧后端的裁剪矩形毫无意义，
  // 而新后端的尺寸边界完全可能不同。没切成功时如实 NotSupported。
  Status SetFrameGeometry(const FrameGeometry& geometry) override {
    if (active_ == nullptr) {
      return Status::NotFound;
    }
    return active_->SetFrameGeometry(geometry);
  }

  // 光标烘焙开关跟着**当前**后端走（与 SetFrameGeometry 同一条理由）。没有活动后端时
  // 如实 NotSupported：这时候"关掉了烘焙"是一个没有对象可谈的承诺。
  Status SetCursorBaking(bool enabled) override {
    return active_ != nullptr ? active_->SetCursorBaking(enabled) : Status::NotSupported;
  }

  bool cursor_baked() const override { return active_ != nullptr && active_->cursor_baked(); }

  std::vector<DisplayInfo> EnumerateDisplays() const override { return wgc_display_.EnumerateDisplays(); }

  void Shutdown() override {
    wgc_display_.Shutdown();
    dxgi_.Shutdown();
    wgc_window_.Shutdown();
    gdi_.Shutdown();
    active_ = nullptr;
  }

 private:
  CaptureBackend* BackendFor(CaptureLevel level) noexcept {
    switch (level) {
      case CaptureLevel::WgcDisplay:
        return &wgc_display_;
      case CaptureLevel::DxgiDuplication:
        return &dxgi_;
      case CaptureLevel::WgcWindow:
        return &wgc_window_;
      case CaptureLevel::GdiDesktop:
        return &gdi_;
      case CaptureLevel::X11Shm:
      case CaptureLevel::LockScreen:
        // 这两个档位不归 MediaEngine 管：X11Shm 是 Linux 专有，LockScreen 由会话层
        // 在锁屏时直接换成另一条 CaptureBackend（共享段读取器）。返回 nullptr 让调用方
        // 如实拒绝，而不是退回 gdi_ 假装这一级可用。
        break;
    }
    return nullptr;
  }

  WgcCapture wgc_display_{false};
  DxgiCapture dxgi_;
  WgcCapture wgc_window_{true};
  GdiCapture gdi_;
  CaptureBackend* active_{nullptr};
  CaptureLevel requested_{CaptureLevel::WgcDisplay};
};

// ---------------------------------------------------------------------------
// MediaEngine 实现
// ---------------------------------------------------------------------------
// 一个类同时实现 MediaEngine 与 CaptureBackend：`capture()` 必须返回「会记账的后端」，
// 而帧计数只有引擎知道。用「引擎 + 计数包装」两个对象，会引入「上层手里拿的是包装还是门面」
// 这个到处要传参的问题；自己实现一层转发最简单，也最不容易出现两份计数。
class WinMediaEngine final : public MediaEngine, public CaptureBackend {
 public:
  // ---- MediaEngine ----
  Status Init(const MediaConfig& config) override {
    EnsureDpiAwareness();
    // 只读数值字段；MediaConfig.profile 刻意**不读**：平台层不得感知 profile
    // （边界规则③⑤）。这里的检查是参数合法性校验，不是能力裁剪 ——
    // 真正生效的捕获参数是调用方随后构造的 CaptureRequest。
    if (config.max_width > 32767 || config.max_height > 32767) {
      return Status::InvalidArgument;  // 超过 D3D11 常规纹理边长，一定是上层算错了
    }
    if (config.max_fps > 240) {
      return Status::InvalidArgument;
    }
    // max_bitrate_kbps / prefer_hardware / use_udp 属于编码与传输，本交付不涉及，故不应用。
    initialized_ = true;
    running_ = false;
    return Status::Ok;
  }

  Status Start() override {
    if (!initialized_) {
      return Status::InvalidArgument;
    }
    // 捕获会话是在 capture().Init(request) 里启动的（契约如此），Start 只翻转运行标志。
    running_ = true;
    return Status::Ok;
  }

  Status Stop() override {
    running_ = false;
    capture_.Shutdown();
    wake_lock_.reset();
    // Stop 之后必须保证「本地没有残留按键」：错误要上报，不能吞
    // （吞掉的表现是用户键盘一直粘着某个键，几乎无从排查）。
    return input_.ReleaseAll();
  }

  CaptureBackend& capture() override { return *this; }
  InputBackend& input() override { return input_; }
  // 光标通道的只读来源（schema_rev 26）。恒非空：这台机器一定有指针可读（会话 0 里读不到
  // 时 ReadCursor 返回 false，由上层如实处理，而不是在这里假装"这个平台没有光标"）。
  CursorSource* cursor_source() override { return &cursor_source_; }

  // 降规格（--max-width / --scale）的 Windows 实现。GDI 句柄在第一次 Scale 时才建：
  // 不缩放的会话（绝大多数）一个 GDI 表面都不该多出来。
  FrameScaler* scaler() override { return &scaler_; }

  EncoderCaps QueryCaps() const override {
    // F31：报**实测**能力，不再一律 false/0。
    //
    // 为什么不是「这个引擎里有没有编码器」：MediaEngine 这个接口不持有编码器实例
    //（编码器生命周期在 runner 里，CreateVideoEncoder 是独立入口）。caps 的语义是
    // 「本机平台能提供什么」——所以答案是 MF 侧的实测探测（encoder_mf.cpp 的
    // ProbeMfEncoderCaps），而不是本类的成员状态。
    //
    // 探测不到的东西保持 false/0：上层拿 caps 决定 profile/码率/分辨率，
    // 报假 true 的代价是「profile 落在一个不存在的编码器上」，错误点在很远的地方才暴露。
    return ProbeMfEncoderCaps();
  }

  Status RequestKeyframe(KeyframeReason reason) override {
    // 没有编码器就没有关键帧可请求。返回 NotSupported 而不是假 Ok：假 Ok 会让上层
    // 「花屏 → 请求关键帧」的逻辑永远得不到响应，表现为偶发花屏永不恢复，而日志全是成功。
    last_keyframe_reason_ = reason;
    return Status::NotSupported;
  }

  MediaStats Stats() const override {
    MediaStats stats;
    stats.level = capture_.level();
    stats.frames_captured = frames_captured_;
    stats.frames_encoded = 0;  // 没有编码器
    stats.dropped_frames = static_cast<std::uint32_t>(dropped_frames_);
    stats.fps = CurrentFps();
    // bitrate_kbps / rtt_ms 需要编码器与传输层数据，本层拿不到，保持 0 而不是估一个数。
    stats.bitrate_kbps = 0;
    stats.rtt_ms = 0;
    return stats;
  }

  // ---- CaptureBackend（转发给内部门面，并在 Acquire 里记账）----
  CaptureLevel level() const noexcept override { return capture_.level(); }

  Status Init(const CaptureRequest& request) override {
    const Status status = capture_.Init(request);
    // 采集真的起来了才持电源请求：显示器一进省电，DWM 就停合成，WGC 拿不到新帧，
    // 远端看到的是「画面定格」而会话还活着（GDI 更隐蔽：它继续 BitBlt 那个冻结表面）。
    // Init 失败时不持 —— 这一级马上会被阶梯换掉，没有画面要保。
    if (IsOk(status) && !wake_lock_.has_value()) {
      wake_lock_.emplace();
      // 一行诊断：现场出现「屏幕灭了画面停了」时，必须能分清是「我们没请求」还是
      // 「策略没遵守」—— 只靠代码审阅这两件事看起来一模一样。
      std::fprintf(stderr, "session_wakelock held=%d\n", wake_lock_->active() ? 1 : 0);
      std::fflush(stderr);
    }
    return status;
  }

  Status Acquire(FrameBuffer* out) override {
    const Status status = capture_.Acquire(out);
    NoteCapture(status);
    return status;
  }

  Status SetFrameGeometry(const FrameGeometry& geometry) override {
    return capture_.SetFrameGeometry(geometry);
  }

  Status SetCursorBaking(bool enabled) override { return capture_.SetCursorBaking(enabled); }

  bool cursor_baked() const override { return capture_.cursor_baked(); }

  void Release(FrameBuffer* frame) override { capture_.Release(frame); }

  std::vector<DisplayInfo> EnumerateDisplays() const override { return capture_.EnumerateDisplays(); }

  void Shutdown() override {
    capture_.Shutdown();
    // 会话结束就还原：抬着的 ES_* 请求会一直阻止系统进低功耗，不能留到进程退出。
    wake_lock_.reset();
  }

  bool running() const noexcept { return running_; }
  KeyframeReason last_keyframe_reason() const noexcept { return last_keyframe_reason_; }

 private:
  void NoteCapture(Status status) {
    if (IsOk(status)) {
      ++frames_captured_;
      marks_[mark_head_] = NowMicros();
      mark_head_ = (mark_head_ + 1) % kFpsRingSize;
      if (mark_count_ < kFpsRingSize) {
        ++mark_count_;
      }
    } else if (status != Status::Timeout) {
      // Timeout 是 NoFrame（静态桌面 / 最小化窗口），不算丢弃；其余都是真的丢了一帧。
      ++dropped_frames_;
    }
  }

  std::uint32_t CurrentFps() const {
    if (mark_count_ == 0) {
      return 0;
    }
    const std::uint64_t now = NowMicros();
    std::uint32_t count = 0;
    for (std::size_t index = 0; index < mark_count_; ++index) {
      const std::uint64_t mark = marks_[index];
      if (mark != 0 && now >= mark && (now - mark) <= kFpsWindowUs) {
        ++count;
      }
    }
    return count;
  }

  SwitchableCapture capture_;
  GdiFrameScaler scaler_;
  // 光标通道的只读来源（schema_rev 26）。无状态：每次 ReadCursor 都现读系统光标，
  // 所以不存在「缓存了已销毁的 HCURSOR」这种野指针（与 capture_cursor.cpp 的注释同一条理由）。
  WinCursorSource cursor_source_;
  // 会话期的电源请求（显示器省电 / 整机休眠）。只在采集会话在的时候有值 ——
  // optional 是刻意的：它同时表达「现在有没有持锁」，reset 就等于还原（见 session_wakelock.hpp）。
  std::optional<SessionWakeLock> wake_lock_;
  WinInput input_;
  bool initialized_{false};
  bool running_{false};
  KeyframeReason last_keyframe_reason_{KeyframeReason::Start};

  std::uint64_t frames_captured_{0};
  std::uint64_t dropped_frames_{0};
  // 环形缓冲而不是 deque：采集线程每秒上千次 Stats() 时不该有任何分配。
  std::array<std::uint64_t, kFpsRingSize> marks_{};
  std::size_t mark_count_{0};
  std::size_t mark_head_{0};
};

}  // namespace

}  // namespace win

// ---------------------------------------------------------------------------
// 唯一导出符号
// ---------------------------------------------------------------------------
// ⚠ 必须在 nycdesk::media 里定义（**不在** nycdesk::media::win 里）：
// 冻结契约声明的是 `nycdesk::media::CreateMediaEngine`，放错命名空间链接期会报
// LNK2019「无法解析的外部符号 CreateMediaEngine@media@nycdesk」—— 而库本身链接成功，
// 看起来像「忘了把 .cpp 加进目标」，其实只是多套了一层 namespace。
Status CreateMediaEngine(MediaEngine** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  // 不抛异常：new(nothrow) + 判空。异常只留给不变量破坏，初始化失败是**可预期**的。
  auto* engine = new (std::nothrow) win::WinMediaEngine();
  if (engine == nullptr) {
    return Status::Internal;
  }
  *out = engine;
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
