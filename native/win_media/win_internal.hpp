// native/win_media 内部头：平台层私有声明，只被本目录的 .cpp 与 tests/ 下的探针使用。
//
// 边界纪律（tools/ci/boundary_check.py 规则 ①②③⑤ 零容忍）：
//   * 这里只允许 OS API 与 D3D/DXGI/WGC 句柄，不允许出现业务逻辑（黑帧判定、阶梯决策、
//     坐标数学一律在 native/common，本目录只执行）；
//   * 不允许 include black_frame.hpp / capture_ladder.hpp / session_state.hpp /
//     frame_assembler.hpp / display_map.hpp —— 但 media/interfaces.hpp 会**间接**带进来
//     （CaptureLevel / DisplayInfo / PixelFmt 都是公共类型），所以这里只经它取类型；
//   * 不允许出现 profile 类型限定名与派生字面量（Yuv444 / 1440 / 12000 …），
//     参数一律来自注入的 MediaConfig / CaptureRequest。
//
// 为什么要一个内部头：WGC 与 DXGI 两条路径的「GPU 纹理 → CPU 缓冲」读回逻辑必须**只有一份**
// （否则两份 CopyResource/Map 会各自演化出不同的 stride 假设，正是 QA 抓过的复制工程问题）。

#ifndef NYCDESK_WIN_MEDIA_WIN_INTERNAL_HPP_
#define NYCDESK_WIN_MEDIA_WIN_INTERNAL_HPP_

#if !defined(_WIN32)
#error "native/win_media 只能在 Windows 上编译"
#endif

// 必须在 windows.h 之前：WIN32_LEAN_AND_MEAN 省掉 winsock1/wincrypt 等会与 C++ 标准库抢名的头，
// NOMINMAX 关掉 min/max 宏（否则 <algorithm> 里的 std::min 会被宏替换成语法错误）。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <hstring.h>
#include <inspectable.h>
#include <roapi.h>
#include <shellscalingapi.h>
#include <winstring.h>

#include <windows.foundation.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.directx.direct3d11.h>

#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "win_text.hpp"

#include "nycdesk/input/local_input.hpp"
#include "nycdesk/media/capture_plan.hpp"
#include "nycdesk/media/cursor_bake.hpp"
#include "nycdesk/media/cursor_source.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/media/viewer.hpp"

namespace nycdesk {
namespace media {
namespace win {

using Microsoft::WRL::ComPtr;

// C++/WinRT 的 interop 头把这个类声明在 Windows::Graphics::DirectX::Direct3D11 里
// （既不在全局命名空间，也不在 ABI:: 下）；给个短别名，免得每处都写四层。
// 顺带提醒：同一份 interop 头里的 IGraphicsCaptureItemInterop 反而是**全局**的
// （它用 DECLARE_INTERFACE_IID_ 宏），两者前缀不一致是 SDK 的历史包袱。
using DxgiInterfaceAccess = Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;

// d3d_scale.hpp 是本头里的成员类型；它自己 include 本头（要用 StatusFromHr 与 OS 头），
// 所以这里只允许前向声明 —— 直接 include 会形成循环。定义在使用它的 .cpp 里可见即可
// （WgcCapture 的析构函数在 capture_wgc.cpp 里定义，那里有完整的类型）。
class D3dFrameDownscaler;

// ---------------------------------------------------------------------------
// HRESULT → Status
// ---------------------------------------------------------------------------
// 全平台层只有这一处把 COM/DXGI 错误码翻成 Status。分散翻译的结果是同一个
// DXGI_ERROR_ACCESS_LOST 在三个文件里分别变成 Internal / IoError / NotSupported，
// 上层阶梯就分不清「换一级」和「整体放弃」。
Status StatusFromHr(long hr) noexcept;

// 把 HRESULT 写成可读文本（形如 "0x887A0026"），只用于日志与探针输出。
const char* HrText(long hr, char* buffer, std::size_t capacity) noexcept;

// 记录「哪一步失败了、原始 HRESULT 是多少」。写进进程级单槽，由 win_probe_hooks.hpp 读出。
// 为什么要保留原始错误码：Status 只有 7 个值，DXGI 的 UNSUPPORTED（跨适配器）
// 与 E_ACCESSDENIED（锁定会话/安全桌面）都会被翻成 NotSupported，但**处理方式完全不同**
// —— 前者只能换路径，后者解锁屏幕就好。报告里必须能区分这两件事。
void NoteCaptureError(const wchar_t* stage, long hr) noexcept;

// ---------------------------------------------------------------------------
// 捕获诊断行（只为「为什么落到这一级」服务）。hr == 0 的约定含义是
// 「这一步没有失败，是它**回答**了不支持」（例如 GraphicsCaptureSession::IsSupported 返回 false
// 时不产生任何错误码）—— 不许在这种情况下编一个 HRESULT 出来。
// ---------------------------------------------------------------------------
// 宿主的 capture_level= 那一行是**结果**，阶梯打的「捕获级别 X 初始化失败（NotSupported）」
// 是**抽象之后**的 Status —— 两者都回答不了「WGC 在这台机器上到底败在哪一步」。
// NotSupported 同时覆盖企业策略禁用、跨适配器、锁定会话三种情况，处置完全不同。
// 所以失效点自己打一行固定形状的诊断（backend/stage/hr 三元组），前缀 capture_diag：
//   capture_diag backend=wgc_display stage=CreateForMonitor hr=0x80070005
// 不用 JSON：平台层不做协议编解码（boundary 规则③），这是给人 grep 的日志。
void ReportCaptureFailureHr(const char* backend, const wchar_t* stage, long hr) noexcept;
void ReportCaptureFailureStatus(const char* backend, const wchar_t* stage, Status status) noexcept;

// 初始化成功时也打一行：只有「失败有 HRESULT」而没有「成功长什么样」，
// 报告里就无法排除「这一级压根没被尝试」（CREW 的「好东西必须存在」判据）。
void ReportCaptureReady(const char* backend, bool cursor_baked) noexcept;

// 逐帧捕获时间线，**默认关闭**（NYCDESK_CAPTURE_TRACE 非空且不是 "0" 时打开）。
//
// 为什么需要它：一次「画面卡」可能来自三个完全不同的地方 —— 等 DWM 出帧（wait）、
// 纹理读回（copy）、还是上层限帧节奏。只报一个 fps 数字时，20fps 既可能是「合成器只有 20Hz」，
// 也可能是「我们自己每帧等了 50ms」，两者的处置完全相反。把三段分开打，报告里的数字才可复核。
// 为什么默认关闭：60fps 长稳下逐帧 fprintf 就是每秒 60 行，会把真正的首因埋掉。
// 只给「有新帧」和「预算耗尽」两种结局各打一行；outcome 就是 "frame" / "timeout"。
void TraceCaptureFrame(const char* backend, const char* outcome, std::uint64_t wait_us,
                       std::uint64_t copy_us) noexcept;
bool CaptureTraceEnabled() noexcept;

// 捕获后端统一的**失败返回**：打诊断行 + 记原始码 + 翻成 Status。
// 为什么收成一个函数：失败点有十几处，三行样板重复既拉高复制率，又让「以后新加一个失败点
// 忘了留 HRESULT」成为默认可能 —— 而「为什么落到 GDI」正是靠这些行回答的。
Status CaptureFailureHr(const char* backend, const wchar_t* stage, long hr) noexcept;
Status CaptureFailureStatus(const char* backend, const wchar_t* stage, Status status) noexcept;

// ---------------------------------------------------------------------------
// 系统光标（GDI / DXGI 两条路径共用）
// ---------------------------------------------------------------------------
// 系统光标的一次快照。screen_x/screen_y 是**热点**在虚拟桌面里的位置（可为负）：
// 副屏在主屏左侧/上方时，整块桌面坐标都是负的，合成前必须和这块屏的原点相减。
//
// 为什么每帧重读而不是缓存 HCURSOR 句柄：句柄由光标所有者管，SetCursor/DestroyCursor
// 之后我们手里那个就是野指针；而且动画光标（*.ani，转动的沙漏）会**换帧不换命中点**，
// 缓存句柄会把动画冻在第一次读到的那一帧。代价是每帧 3 个 GDI 临时对象（读完即删）。
struct CursorState {
  media::CursorShape shape;
  std::int32_t screen_x{0};
  std::int32_t screen_y{0};
};

// 读当前光标。false = 这一刻没有可画的光标（未显示 / 光标属主没给形状 / 位图读失败），
// 上层必须据此**不要**假装画了 —— cursor_baked 说的是「本路径负责画光标」，
// 而这一帧到底有没有指针由返回值回答。
bool ReadSystemCursor(CursorState* out) noexcept;

// 光标通道的只读来源（schema_rev 26）：GetCursorInfo + GetIconInfo 的一次快照。
//
// 为什么复用 ReadSystemCursor 而不是再写一份 GetCursorInfo：合成（capture_gdi/dxgi 每帧
// 把指针画进帧）与上报（光标通道）读的必须是**同一份**事实 —— 两份读法迟早对「单色光标的
// 掩码高度是两倍」这类细节有不同的处理，于是画面里的指针与合成出来的指针在形状切换时
// 差一瞬间，肉眼可见。
//
// 只读：本类没有任何注入能力，测试也不得借它移动真实指针。
class WinCursorSource final : public CursorSource {
 public:
  bool ReadCursor(CursorSample* out) override;
};

// 把指定的图标/光标形状读成 CursorShape（alpha 与 AND/XOR 两条来源都在这里翻译）。
// 与 ReadSystemCursor 分开的唯一理由是**可测**：系统当前用的是哪个光标由用户的手决定，
// 而这张翻译表必须用合成光标覆盖两条来源（32bpp 带 alpha / 1bpp 掩码）。
bool ReadCursorShapeFromIcon(HICON icon, CursorShape* out) noexcept;

// ---------------------------------------------------------------------------
// 进程级初始化
// ---------------------------------------------------------------------------
// 一次性调用 SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)。
// 为什么必须在任何 HWND / 显示器查询之前：不声明 DPI 感知时，GDI 的 BitBlt 与
// GetMonitorInfo 返回的是**被系统缩放后**的逻辑值，4K + 150% 下会少抓 1/3 的像素，
// 而 WGC 的 item.Size() 仍是物理像素 —— 两条路径的帧尺寸从此对不上。
void EnsureDpiAwareness() noexcept;

// ---------------------------------------------------------------------------
// 设备
// ---------------------------------------------------------------------------
struct DeviceBundle {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<IDXGIAdapter1> adapter;
  D3D_FEATURE_LEVEL feature_level{D3D_FEATURE_LEVEL_11_0};

  bool ready() const noexcept { return device != nullptr && context != nullptr; }
  void Reset() noexcept;
};

// 创建带 BGRA 支持的 D3D11 设备。
// adapter_index < 0 表示默认适配器（系统选）；>= 0 时指定枚举序（DXGI 复制必须用目标输出
// 所属的那块适配器，跨适配器复制会返回 DXGI_ERROR_UNSUPPORTED）。
Status CreateDeviceBundle(int adapter_index, DeviceBundle* out);

// DXGI 的 LUID 是高低两半：拼成一个 u64 才能进 common 的纯数据表（那边不认识 LUID 结构体）。
// 0 是「未知」的哨兵值，而 LUID{0,0} 在真实系统上不会出现（ALL_LUID 只用于特殊 API），
// 所以这里不需要再额外带一个 valid 位。
inline std::uint64_t PackLuid(const LUID& luid) noexcept {
  return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(luid.HighPart)) << 32) |
         static_cast<std::uint64_t>(static_cast<std::uint32_t>(luid.LowPart));
}

// 这块输出自报的父适配器 LUID（取不到返回 0）。
inline std::uint64_t OutputOwnerLuid(IDXGIOutput* output) noexcept {
  if (output == nullptr) {
    return 0;
  }
  ComPtr<IDXGIAdapter> parent;
  DXGI_ADAPTER_DESC desc{};
  if (FAILED(output->GetParent(IID_PPV_ARGS(parent.ReleaseAndGetAddressOf()))) || parent == nullptr ||
      FAILED(parent->GetDesc(&desc))) {
    return 0;
  }
  return PackLuid(desc.AdapterLuid);
}

// 目标输出落在哪块适配器上（DXGI 的枚举序，与 CreateDeviceBundle 的下标同一套编号）。
struct OutputAdapterRef {
  int adapter_index{-1};     // -1 = 没枚举到（虚拟显示器/远程会话/输出未挂到桌面）
  unsigned output_index{0};  // 命中时为目标适配器内的输出序
  // 以下四个是 NYCD-148 加的**身份**事实（改前只有上面两个枚举序）：
  unsigned matches{0};             // 与目标矩形完全一致的输出个数（>1 = 同一矩形被多处上报/克隆）
  bool owner_verified{false};      // 目标输出的父适配器 LUID 在适配器表里对上了
  int reported_adapter_index{-1};  // 目标输出**自报**在哪块适配器下（可能与 adapter_index 不同）
  std::uint64_t expected_luid{0};  // 目标输出的父适配器 LUID；设备建好后要拿它核对
};

// 按虚拟桌面矩形找「由哪块适配器扫描输出这块区域」。
//
// 为什么两条捕获路径都要问这一句：WGC 的帧是 DWM 合成结果的**共享纹理**，设备建在别的适配器上时
// 每一帧都要走一次跨适配器拷贝；DXGI 的 DuplicateOutput 更是直接返回 DXGI_ERROR_UNSUPPORTED。
// 两者都不会以「错误」的形式出现，只表现为「很慢」或「这一级不可用」。
// 判定规则在 common 的 PickCaptureAdapter 里（有单测）：只认完全一致；**身份优先于枚举序**
// —— 输出自报在哪块适配器下不算数，IDXGIOutput::GetParent 给出的父适配器 LUID 才算。
// 这条是 2026-12-05 现场归因的结论：混合显卡机器上「枚举序」与「输出属于谁」是两件事，
// 而按枚举序建设备的故障形态是「帧出得来、永远不变、没有错误码」。
OutputAdapterRef FindOutputAdapter(const RECT& rect) noexcept;

// 把「这次设备到底建在哪块适配器、核对过没有」写进 capture_diag。
// 「输出在哪块 / 设备在哪块」必须同时出现在日志里：只有一块的时候，跨适配器这条故障
// 无法从报告里复核，只能看到一句「WGC 很慢」。
// stage 传调用点（WGC 用 "Adapter"，DXGI 保留原来的 "DuplicateOutputAdapter"）——
// 这两行各自都有历史证据按 stage 名 grep，形状不能因为共用实现就改掉。
//
// ref 给的是「被采集输出属于谁」（expected_luid），actual 是这次真正建出来的设备所在适配器：
// 两者 LUID 不一致时**另起一行** cross_adapter=1，而不是塞进同一行 —— 前一行是现场报告里
// 第一眼要读的结论，多一个字段就少一次误读。
void ReportCaptureAdapter(const char* backend, const wchar_t* stage, const OutputAdapterRef& ref,
                          IDXGIAdapter1* actual) noexcept;

// ---------------------------------------------------------------------------
// 显示器
// ---------------------------------------------------------------------------
struct MonitorRecord {
  HMONITOR monitor{nullptr};
  RECT rect{};         // 虚拟桌面坐标，可为负（副屏在主屏左侧/上方）
  DisplayInfo info{};  // 交给上层的纯数据（id/name/rect/dpi/scale/primary）
};

// 枚举所有显示器，结果按「主屏优先，然后按 x、y 升序」排序后分配 id（1..N）。
// 排序是为了 id 在同一布局下**稳定**：EnumDisplayMonitors 的原始顺序不保证跨启动一致。
std::vector<MonitorRecord> EnumerateMonitors();

// display_id == 0 表示主屏；找不到返回 nullptr。
const MonitorRecord* FindMonitor(const std::vector<MonitorRecord>& monitors, std::uint32_t display_id) noexcept;

// 把「按请求挑目标显示器、记下 id 与虚拟桌面原点」这段收成一处。
// GDI 与 DXGI 的 Init 前半段本来就逐字相同（两个文件各抄了一份，dup 门禁记了 88 token），
// 差别只在拿到目标之后怎么建表面，所以只抽这段。
Status ResolveCaptureTarget(const CaptureRequest& request, MonitorRecord* target);

// Init 的**更前面半步**也与 ResolveCaptureTarget 一样是逐字重复：提 DPI 感知 → 解析目标。
// 顺序是契约（DPI 感知必须先于任何一次显示器枚举，否则 150% 缩放下 origin 会算成逻辑坐标），
// 所以它跟上面那条一起收成一处；各后端只保留自己的 Shutdown 与建表面。
Status BeginCaptureInit(const CaptureRequest& request, MonitorRecord* target,
                        std::uint32_t* display_id, std::int32_t* origin_x,
                        std::int32_t* origin_y);

// 只取纯数据视图（CaptureBackend::EnumerateDisplays 的返回值）。
std::vector<DisplayInfo> ToDisplayInfos(const std::vector<MonitorRecord>& monitors);

// ---------------------------------------------------------------------------
// GPU 纹理 → CPU 缓冲读回（WGC 与 DXGI 共用，只有一份实现）
// ---------------------------------------------------------------------------
struct FrameLayout {
  std::uint16_t width{0};
  std::uint16_t height{0};
  std::uint32_t stride{0};
  std::size_t size{0};
  PixelFmt format{PixelFmt::BGRA8};
};

// 把一次成功读回的布局填成上层可见的 FrameBuffer 描述符（WGC 与 DXGI 共用）。
// 这段逐字段搬运必须只有一份：两份拷贝曾让 WGC 漏更新 stride，画面整体斜切。
// 两者唯一的语义差异是 cursor_baked —— WGC 可能把光标烘焙进帧，DXGI 不会。
inline void FillFrameFromLayout(const FrameLayout& layout, std::uint8_t* data, std::size_t capacity,
                                std::uint32_t display_id, std::uint64_t timestamp_us, bool cursor_baked,
                                FrameBuffer* out) noexcept {
  out->data = data;
  out->capacity = capacity;
  out->size = layout.size;
  out->width = layout.width;
  out->height = layout.height;
  out->stride = layout.stride;
  out->format = layout.format;
  out->display_id = display_id;
  out->timestamp_us = timestamp_us;
  out->cursor_baked = cursor_baked;
}

class StagingReader {
 public:
  // 把 source 拷贝到 CPU 缓冲。buffer 会被 resize 并保持分配（后端复用它，不每帧 new）。
  // 只支持 BGRA8：非 BGRA 的桌面格式（HDR 的 R10G10B10A2 / R16G16B16A16_FLOAT）返回
  // NotSupported 而不是偷偷截断通道 —— 通道位宽错位出的画面「看起来有内容」，最难查。
  Status Read(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source,
              std::vector<std::uint8_t>* buffer, FrameLayout* layout);

  // 只拷 region 这一块（源像素坐标），输出就是 region 的尺寸。
  //
  // 为什么「1:1 裁剪」不走视频处理器：它的缩放滤波在 1:1 上也未必是恒等（浮点相位 +
  // 色彩空间），而 1:1 模式的验收判据是**逐像素相同**（见 interfaces.hpp 的 FrameScaler
  // 契约）。CopySubresourceRegion 是按定义精确的拷贝，这条路径不给自己留「大概相等」。
  Status ReadRegion(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source,
                    const RECT& region, std::vector<std::uint8_t>* buffer, FrameLayout* layout);

  void Reset() noexcept;

 private:
  Status EnsureStaging(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& source_desc);
  // staging 已就绪（尺寸/格式 align 好）之后的 Map + 逐行拷贝 + 填 layout。
  // Read 与 ReadRegion 只差「怎么把像素搬进 staging」，出 CPU 的那一段必须只有一份。
  Status CopyOut(ID3D11DeviceContext* context, std::uint32_t width, std::uint32_t height,
                 std::vector<std::uint8_t>* buffer, FrameLayout* layout);

  ComPtr<ID3D11Texture2D> staging_;
  UINT staging_width_{0};
  UINT staging_height_{0};
  DXGI_FORMAT staging_format_{DXGI_FORMAT_UNKNOWN};
};

// ---------------------------------------------------------------------------
// 帧时间戳
// ---------------------------------------------------------------------------
// 单调时钟（QPC），单位微秒。不用 GetTickCount64：它的 15.6ms 精度会把 30fps 的
// 帧间隔量成 15/31ms 两档，fps 统计直接失真。
std::uint64_t NowMicros() noexcept;

// ---------------------------------------------------------------------------
// 捕获后端
// ---------------------------------------------------------------------------
// WGC 显示器 / WGC 窗口共用一套实现（两者只有「建 item 的那一步」不同），
// 拆成两个类就会有两份帧池/会话/读回代码。
class WgcCapture final : public CaptureBackend {
 public:
  explicit WgcCapture(bool window_mode) noexcept;
  ~WgcCapture() override;

  WgcCapture(const WgcCapture&) = delete;
  WgcCapture& operator=(const WgcCapture&) = delete;

  CaptureLevel level() const noexcept override;
  Status Init(const CaptureRequest& request) override;
  Status Acquire(FrameBuffer* out) override;
  void Release(FrameBuffer* frame) override;
  std::vector<DisplayInfo> EnumerateDisplays() const override;
  void Shutdown() override;
  Status SetFrameGeometry(const FrameGeometry& geometry) override;
  // 光标通道（schema_rev 26）：客户的显卡会话对象支持 IGraphicsCaptureSession2 时才有这条开关。
  // 拿不到 session2 的老系统返回 NotSupported —— 调用方必须保持烘焙（双光标比无光标更糟）。
  Status SetCursorBaking(bool enabled) override;
  // 光标是否真的被合进了画面（WGC 的 IsCursorCaptureEnabled 生效才算 true）。
  // 上层据此决定本地是否要再叠一个光标，报告里也必须如实写 —— 猜 true 会导致双光标。
  bool cursor_baked() const noexcept override { return cursor_baked_; }
  // 捕获是否被要求带黄色边框（Win11 上取消边框需要用户授权，失败时如实降级）。
  bool border_required() const noexcept { return border_required_; }

 private:
  const char* backend_name() const noexcept;
  Status CreateItem(HMONITOR monitor, HWND window);
  // 当前 item 是否可复用（目标一致且系统没把它关掉）。
  bool ItemReusable(HMONITOR monitor, HWND window);
  void ReleaseItem() noexcept;
  Status CreateSession(std::uint32_t max_fps, bool allow_cursor);
  Status RecreatePool(SIZE size);
  // 把这一帧纹理读成 CPU 帧：整帧 / 只裁一块 / 缩到目标尺寸三条路，按 geometry_ 选。
  Status ReadWithGeometry(ID3D11Texture2D* texture);

  bool window_mode_{false};
  DeviceBundle bundle_;
  ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem> item_;
  ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool> pool_;
  ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession> session_;
  ComPtr<IInspectable> dxgi_device_;  // WinRT 侧 IDirect3DDevice 包装

  // 目标 item 的「身份」：每个 GraphicsCaptureItem 占一个内核句柄，且 **Close() 也不归还**
  // （Win11 26200 实测：40 次 CreateForMonitor → GetProcessHandleCount +40，Close+Release 之后仍 +40）。
  // 阶梯每次换级都会重 Init，若每次重建 item 就是线性泄漏（QA 实测 +2/轮），所以：
  // item 只在「目标变了 / 失效了」时重建，稳态切级句柄数不动。
  HMONITOR item_monitor_{nullptr};
  HWND item_window_{nullptr};

  SIZE pool_size_{0, 0};
  std::uint32_t display_id_{0};
  // 单帧等待预算（微秒）：由 CaptureRequest.max_fps 推出一个帧间隔，夹在 [15ms, 100ms]。
  // 这个等待发生在会话主循环里，所以它同时是「输入事件最多被推迟多久」的上界（见 capture_plan.hpp）。
  std::uint64_t acquire_budget_us_{33'333};
  // 会话期间是否已经抬过进程计时器精度（Shutdown 必须成对还原，见 capture_wgc.cpp 的常量说明）。
  bool timer_resolution_raised_{false};
  bool started_{false};
  bool cursor_baked_{false};
  bool border_required_{false};
  bool access_lost_{false};  // item 被关闭 / 会话失效 → 上层需要重新 Init

  StagingReader reader_;
  std::vector<std::uint8_t> buffer_;
  FrameLayout layout_{};
  std::uint64_t last_timestamp_us_{0};

  // ---- 裁剪 + 缩放（SetFrameGeometry）----
  //
  // 帧从来不在 CPU 上，所以缩放的唯一便宜做法是在它离开 GPU 之前做完：视频处理器 Blt 到
  // 目标尺寸的纹理上，再读回那一块（1080×606=2.6MB，不是 1920×1080=8.3MB）。
  // 三条路按需选：只是裁 → CopySubresourceRegion（逐像素精确）；要缩 → 视频处理器；
  // 都没有 → 整帧读回（与改前逐字节一致）。
  FrameGeometry geometry_{};           // 最近一次请求（region 全 0 = 整帧；out 为 0 = 不缩放）
  bool geometry_active_{false};        // 上一次 Acquire 是否真的按 geometry_ 交了帧
  bool gpu_scale_failed_{false};       // 视频处理器不可用（一次判定）：之后不再试，直说 NotSupported
  bool gpu_scale_reported_{false};     // 诊断行只打一次，逐帧打会把 stderr 灌满
  std::unique_ptr<D3dFrameDownscaler> gpu_;
  StagingReader scaled_reader_;        // 与 reader_ 分开：两条路的尺寸不同，共用一个会逐帧重建 staging
};

class DxgiCapture final : public CaptureBackend {
 public:
  DxgiCapture() noexcept;
  ~DxgiCapture() override;

  DxgiCapture(const DxgiCapture&) = delete;
  DxgiCapture& operator=(const DxgiCapture&) = delete;

  CaptureLevel level() const noexcept override;
  Status Init(const CaptureRequest& request) override;
  Status Acquire(FrameBuffer* out) override;
  void Release(FrameBuffer* frame) override;
  std::vector<DisplayInfo> EnumerateDisplays() const override;
  void Shutdown() override;

  // 本路径把光标合进帧（桌面复制本身不含指针，由本层补）。
  bool cursor_baked() const noexcept override { return cursor_baked_; }
  // 光标通道（schema_rev 26）：本层自己合成指针，开关就是查/置一个 bool —— 立刻生效，
  // 不重建复制会话（重建会丢掉那一整段桌面更新）。
  Status SetCursorBaking(bool enabled) override;

  // 复制会话是否已失效（DXGI_ERROR_ACCESS_LOST）：上层必须重新 Init 才能继续。
  bool access_lost() const noexcept { return access_lost_; }

 private:
  DeviceBundle bundle_;
  ComPtr<IDXGIOutputDuplication> duplication_;
  std::uint32_t display_id_{0};
  bool access_lost_{false};
  bool pending_release_{false};

  StagingReader reader_;
  std::vector<std::uint8_t> buffer_;
  FrameLayout layout_{};
  std::uint64_t last_timestamp_us_{0};
  // 目标屏在虚拟桌面里的原点（光标是虚拟桌面坐标，合成前要减掉它）。
  std::int32_t origin_x_{0};
  std::int32_t origin_y_{0};
  bool cursor_baked_{false};
  bool acquire_failure_reported_{false};
};

class GdiCapture final : public CaptureBackend {
 public:
  GdiCapture() noexcept;
  ~GdiCapture() override;

  GdiCapture(const GdiCapture&) = delete;
  GdiCapture& operator=(const GdiCapture&) = delete;

  CaptureLevel level() const noexcept override;
  Status Init(const CaptureRequest& request) override;
  Status Acquire(FrameBuffer* out) override;
  void Release(FrameBuffer* frame) override;
  std::vector<DisplayInfo> EnumerateDisplays() const override;
  void Shutdown() override;
  Status SetFrameGeometry(const FrameGeometry& geometry) override;

  // BitBlt 不含指针，由本层每帧把系统光标合进来（见 capture_cursor.cpp）。
  bool cursor_baked() const noexcept override { return cursor_baked_; }
  // 光标通道（schema_rev 26）：与 DXGI 同一条取舍（合成在本层，开关即时生效）。
  Status SetCursorBaking(bool enabled) override;

 private:
  Status RecreateSurface(std::uint32_t width, std::uint32_t height);

  HDC screen_dc_{nullptr};
  HDC memory_dc_{nullptr};
  HBITMAP bitmap_{nullptr};
  HGDIOBJ previous_object_{nullptr};
  void* bits_{nullptr};
  std::uint32_t width_{0};   // 当前 DIB 的尺寸（= 输出尺寸，可能是裁剪后的 region）
  std::uint32_t height_{0};
  std::uint32_t source_width_{0};   // 整个显示器的尺寸：region 的合法边界按它算
  std::uint32_t source_height_{0};
  std::int32_t origin_x_{0};
  std::int32_t origin_y_{0};
  std::uint32_t display_id_{0};
  bool cursor_baked_{false};
  // 只 BitBlt 这一块（SetFrameGeometry）。全 0 = 整屏，行为与改前逐字节一致。
  // 这是 GDI 这条兜底路径唯一的便宜杠杆：读回的像素少 2/3，全量 BitBlt 的 16ms 就跟着少 2/3
  // （NYCD-113 的 bitblt 拆分证明成本与内容无关，只与读回的像素数有关）。
  SourceRegion region_{};
};

class WinInput final : public InputBackend {
 public:
  WinInput() noexcept;
  ~WinInput() override;

  WinInput(const WinInput&) = delete;
  WinInput& operator=(const WinInput&) = delete;

  // display_id 与协议 session.input.display_id 同口径：0 = 主屏，其余取屏表里的 id。
  // 表里没有这块屏时返回 NotFound —— 回退主屏的策略在 common/input_pipeline，
  // 平台层不替策略层做决定（否则计数与日志会散落在两个层里）。
  Status MouseAbsolute(NormPoint point, std::uint32_t display_id) override;
  Status MouseRelative(RelDelta delta) override;
  // ⚠ 参数类型必须写成 protocol::MouseButton：成员函数名本身就叫 MouseButton，
  // 类作用域里的名字会**遮蔽**外层的同名类型，不限定就会得到 C2061「标识符未定义」。
  Status MouseButton(protocol::MouseButton button, bool down) override;
  Status MouseWheel(std::int16_t delta) override;
  Status MouseWheelX(std::int16_t delta) override;
  Status Key(ScanCode code, bool down, Modifiers modifiers) override;
  // 这条键在当前布局下产不产字符（见 interfaces.hpp 该函数的注释）。
  // 判据是「翻译」而不是「猜」：MapVirtualKey 拿虚拟键、ToUnicodeEx 拿字符，
  // 两者都取**前台窗口所属线程的布局**——注入的键落在那儿，我们的线程布局可能已过期。
  bool KeyProducesCharacter(ScanCode code, Modifiers modifiers) override;
  Status ReleaseAll() override;
  // 文本注入（session.text）：UTF-8 → UTF-16 → KEYEVENTF_UNICODE 逐码元注入。
  // 与 Key() 是两条不相交的通道：Key 走扫描码（受键盘布局约束），Text 走 Unicode
  // （与布局无关，能出中文）。见 interfaces.hpp 该函数的注释。
  Status Text(std::string_view utf8) override;

 private:
  Status Send(const INPUT* inputs, UINT count) noexcept;
  Status SyncModifier(bool want, bool* held, WORD virtual_key) noexcept;

  // 屏表只缓存，不每帧枚举：注入是热路径，EnumDisplayMonitors 每次都要走一遍
  // 显示驱动。刷新时机是「命中失败（可能是刚插上的屏）」或「缓存超过 2 秒」。
  // 坐标数学全部在 common 的 DisplayMap 里（本层只做 OS 调用与注入）。
  void RefreshDisplays();
  DisplayMap display_map_;
  std::uint64_t displays_refreshed_at_ms_{0};

  // 只记录**我们自己按下去**的键：用户手按着的 Ctrl 不能被我们抬起。
  bool ctrl_held_{false};
  bool shift_held_{false};
  bool alt_held_{false};
  bool meta_held_{false};
  std::vector<ScanCode> pressed_keys_;
  bool left_down_{false};
  bool right_down_{false};
  bool middle_down_{false};
  bool x1_down_{false};
  bool x2_down_{false};
};

// ---------------------------------------------------------------------------
// W2.1 渲染器内部探针（仅测试用，不属于产品契约）
// ---------------------------------------------------------------------------
// 帧就绪回调（W2.4 frame pump）：Present 成功写完共享纹理后同步触发。
// 回调运行在 Present 调用线程；回调内不得反向调用渲染器（会与 keyed mutex 自锁）。
// 带回**实际呈现**的帧宽高：纹理尺寸与远端分辨率是两件事，上层（FFI/Dart）只有拿到
// 真实帧尺寸才能把纹理重建成同一尺寸、把 letterbox 与点击落点按真实比例算。
typedef void (*FrameReadyCallback)(void* ctx, std::int64_t texture_id, std::uint16_t width,
                                   std::uint16_t height);
void SetRendererFrameReadyCallback(void* renderer, FrameReadyCallback callback, void* ctx);

// 宽字符串 → UTF-8（NUL 结尾的缓冲区）。设备、显示器、编码器的友好名都是宽字符，
// 而协议 arena 全是 UTF-8。转换本身只有一份实现（win_text.hpp）：改前 audio_wasapi /
// camera_mf / display_win / encoder_probe 各贴一遍，失败语义还各不相同（有的少分配一个
// 字节就让 WideCharToMultiByte 直接失败、名字变空串）。这里只保留「NUL 结尾」这个入口。
inline std::string Utf8FromWide(const wchar_t* wide) {
  return wide == nullptr ? std::string() : nycdesk::win::Utf8FromWide(std::wstring_view(wide));
}

// 从不透明的 OS 句柄字符串（音频端点 id、摄像头符号链接…）算一个稳定的短 id：
// FNV-1a 64 的 16 位小写 hex。为什么不用原文：它含 `\\?\` 前缀、上百字符且可能
// 带不可见字符，进 JSON 与日志都没价值。为什么不用下标：插拔顺序一变 id 就变，
// 主控端记住的设备就对不上了。
inline std::string HandleDigest(const wchar_t* handle) {
  std::uint64_t hash = 1469598103934665603ull;
  if (handle != nullptr) {
    for (const wchar_t* it = handle; *it != L'\0'; ++it) {
      hash ^= static_cast<std::uint64_t>(*it);
      hash *= 1099511628211ull;
    }
  }
  char text[17] = {};
  std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(hash));
  return std::string(text);
}

// 帧级失败原因。为什么需要它：Status 只有 7 个值，而 Present 的「帧数据非法 / 尺寸不支持 /
// 设备丢失 / 其它」都会落在 InvalidArgument / Internal 上；上层要给用户一句有意义的提示
// （「远端分辨率超出上限」和「显卡设备已丢失」的处理方式完全不同），就必须区分。
// 渲染器在失败点记录，调用方在 Present 非 Ok 后读取；不改变 VideoRenderer 冻结契约。
enum class FrameFailure : std::int32_t {
  kNone = 0,
  kFrameInvalid = 1,       // 空指针、stride/size 与声明的宽高对不上、NV12 奇尺寸
  kSizeUnsupported = 2,    // 宽高为 0 或超出 D3D11 纹理上限
  kFormatUnsupported = 3,  // 像素格式不支持（RGBA8 等）
  kDeviceLost = 4,         // DXGI 设备丢失/重置，只能重建设备
  kOther = 5,
};
std::int32_t RendererLastFrameFailure(void* renderer) noexcept;

// Present 收尾时的设备健康判定（ctest 用）：ID3D11Device::GetDeviceRemovedReason 的任何
// 非 S_OK 返回值都意味着设备已经没了（REMOVED / RESET / HUNG / DRIVER_INTERNAL_ERROR）。
// 提成纯函数是为了能断言「设备没了 → kDeviceLost」而不必真的把 GPU 敲挂（TDR 不能由
// 用户态程序制造，见 tests/render_win_test.cpp 的同名用例）。
FrameFailure ClassifyDeviceRemovedReason(std::int32_t reason) noexcept;

// CreateVideoRenderer / CreateRendererForTexture 的实现在 render_win.cpp。
// 下面两个入口存在的唯一理由是让 ctest 在没有窗口、没有 Flutter 的机器上
// 断言「共享纹理真的建出来了」「画质真的对得上」：
//   * 共享纹理句柄非 0 = Init 成功且句柄可交给上层（W2.4 的 FFI 交给 Flutter）；
//   * BGRA 回读是测试专用路径，产品 Present **不做**回读（会把 UI 线程拖进 GPU 等待）。
std::uint64_t RendererSharedHandleForTest(VideoRenderer* renderer) noexcept;

Status ReadRendererBgraForTest(VideoRenderer* renderer, std::vector<std::uint8_t>* out_bgra,
                               std::uint32_t* out_width, std::uint32_t* out_height,
                               std::uint32_t* out_stride);

// W2.2 探针：绝对鼠标轴（0..65535）→ 0..10000 归一化。真实绝对设备（触摸/笔）
// 在 CI 机器上不可得，所以把纯映射单独暴露给 ctest。
std::uint16_t NormalizeAbsoluteAxisForTest(std::int32_t raw_value) noexcept;

// W2.2 探针：把一条原始结构直接喂给采集器的映射逻辑（绕过系统 Raw Input 投递）。
// 存在的理由：某些受管/沙箱会话里 `RegisterRawInputDevices` 会成功但**收不到任何 WM_INPUT**
// （本机实测），此时映射逻辑（set-1 + E0、滚轮 120、绝对轴、按下集合）仍需被确定性覆盖。
bool FeedRawMouseForTest(LocalInputSource* source, const RAWMOUSE& mouse) noexcept;
bool FeedRawKeyboardForTest(LocalInputSource* source, const RAWKEYBOARD& keyboard) noexcept;

}  // namespace win

// F31：本机编码能力的真实探测（实现在 encoder_mf.cpp）。
//
// 为什么放在 win 命名空间之外：它答的是 media 层的 EncoderCaps（MediaEngine::QueryCaps
// 的返回值），不是一个 win 内部工具；media_engine.cpp 直接调用它。
// 探测结果在进程内缓存一次——枚举 MFT 与试装尺寸是毫秒级 COM 调用，而上层可能在
// 每次统计行里问一遍。
EncoderCaps ProbeMfEncoderCaps();

}  // namespace media
}  // namespace nycdesk

// ---------------------------------------------------------------------------
// W2.4 之前先冻结的 C 入口（Flutter Texture 注册侧使用）
// ---------------------------------------------------------------------------
// 返回的句柄是 `nycdesk::media::VideoRenderer*`；生命周期由 DestroyRendererForTexture 管理。
// 句柄只是「归属某个 Flutter texture id 的渲染器」，尺寸/格式仍由 Init/Present 决定，
// 这样 W2.4 的 FFI 不需要知道 D3D11 的任何细节。
extern "C" {
void* CreateRendererForTexture(std::int64_t texture_id);
void DestroyRendererForTexture(void* renderer);
}

#endif  // NYCDESK_WIN_MEDIA_WIN_INTERNAL_HPP_
