// 四段管线探针：把「一帧到底花在哪」拆成 抓屏 / 缩放 / 编码 / 发送 四段，各给 p50/p95。
//
// 为什么需要它：真机证据里 `video_live fps=15.x` 与 `encoder_latency p50_us=2683` 同时成立 ——
// 编码只占 2.7ms，却只出 15 帧/秒。只有把一帧里剩下的 ~63ms 拆开，才能说「是抓屏慢」而不是
// 「大概是抓屏慢」。宿主日志里现有的是 capture_frame(wait_us/copy_us) 与 encoder_latency 两处，
// 缩放与发送两跳没有任何计时，而它们与抓屏在**同一条线程**上串行执行。
//
// 口径（与 host_runner 的 pump_video 对齐，不一致的地方写在下面）：
//   * capture —— CaptureBackend::Acquire() 的墙钟耗时。GDI 全部算在 BitBlt 上；WGC 含
//     「等新帧」的时间（那是 WGC 的语义，不是开销，所以另记 capture_wait 用 Timeout 的次数）。
//   * scale   —— FrameScaler::Scale()（crop + StretchDIBits）。只有 --out-width 非 0 才跑，
//     默认 1080 宽 = 真机那轮 `video_scale src=1920x1080 dst=1080x608` 的同一档。
//   * encode  —— Encode() 提交到返回（与宿主 encoder_latency 同口径），Busy 重试算在内。
//   * send    —— 把这一拍排出的 Annex-B 包写进**本机回环 TCP** 的阻塞 send 时间。
//     真机走的是 transport::SendQueue（分级队列 + socket Tick），这里不复制那一层：
//     这一列只回答「发送这一跳是不是瓶颈」，不是吞吐基准。
//   * period  —— 相邻两次取帧的间隔。--paced 时按宿主 pump_video 的节拍规则走
//     （host_runner.cpp:1271-1278 的三行：到点才取、错过就不追帧），量出来的 fps
//     就是那份规则在 T 落在不同区间时的产物。
//
// 激励（整屏动 / 局部动）由**另一个进程**画：探针自己是测量方，激励的绘制成本必须留在
// 被测线程之外，否则「整屏动」这一列里混进了我们自己的 WM_PAINT。子进程就是本 exe 的
// `--stimulus-only` 模式（同一个 StimulusWindow，与 win_capture_probe 共用一份）。
// 全程不注入任何输入：不调 SendInput/keybd_event/mouse_event，只建一个不抢焦点的置顶窗。
//
// 用法（仓库根，先跑 tools/build/build_win_media.sh）：
//   build/win_media/frame_pipeline_probe.exe --level gdi --motion full
//   build/win_media/frame_pipeline_probe.exe --level wgc-display --motion local --paced
//   build/win_media/frame_pipeline_probe.exe --gpu-scale-split
//   build/win_media/frame_pipeline_probe.exe --level gdi --bitblt-split
//   build/win_media/frame_pipeline_probe.exe --level wgc-display --gpu-scale --motion drag --paced
// 输出：一行 JSON（stdout）+ 若干人读行（stderr）。退出码 0 = 跑完（不判达标）。
//
// --gpu-scale / --region（NYCD-114）：把「裁剪 + 缩放」下推给捕获后端（interfaces.hpp 的
// SetFrameGeometry）。默认**不开** —— 不加这两个开关时本探针与改前逐字节同路径，这样同一份
// 二进制既能量「改前」也能量「改后」，A/B 不掺入探针自身的版本差异。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "bmp_io.hpp"
#include "gdi_fixture.hpp"
#include "pattern.hpp"
#include "probe_args.hpp"
#include "stimulus_window.hpp"

#include "nycdesk/media/frame_scaler.hpp"

#include "d3d_scale.hpp"
#include "frame_scaler_gdi.hpp"
#include "win_internal.hpp"

#include "nycdesk/common/percentile.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/frame_change.hpp"
#include "nycdesk/media/interfaces.hpp"
#include "nycdesk/media/region_filter.hpp"
#include "nycdesk/media/text_mask.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::MakeSpan;
using nycdesk::PercentileMs;
using nycdesk::Status;
using nycdesk::StatusName;
using nycdesk::CaptureLevel;
using nycdesk::media::EncodedPacket;
using nycdesk::media::EncoderConfig;
using nycdesk::media::FrameBuffer;
using nycdesk::media::FrameGeometry;
using nycdesk::media::FrameScaler;
using nycdesk::media::MediaConfig;
using nycdesk::media::MediaEngine;
using nycdesk::media::SourceRegion;
using nycdesk::media::VideoEncoder;

using Clock = std::chrono::steady_clock;

std::uint64_t NowUs() {
  static const Clock::time_point origin = Clock::now();
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - origin).count());
}

void SleepMs(int ms) { ::Sleep(static_cast<DWORD>(ms > 0 ? ms : 0)); }

// 分段耗时（微秒）。percentile.hpp 的 PercentileMs 是**单位无关**的最近秩实现（名字里的 Ms
// 来自它最初的调用方），这里直接喂微秒，避免再抄一份百分位。
struct Samples {
  std::vector<std::uint32_t> us;

  void Add(std::uint64_t value) {
    us.push_back(static_cast<std::uint32_t>(value > 0xFFFFFFFFull ? 0xFFFFFFFFull : value));
  }
  double P(double percent) const {
    if (us.empty()) {
      return 0.0;
    }
    return static_cast<double>(PercentileMs(us, percent));
  }
};

std::string LevelArg(CaptureLevel level) {
  switch (level) {
    case CaptureLevel::WgcDisplay:
      return "wgc-display";
    case CaptureLevel::DxgiDuplication:
      return "dxgi";
    case CaptureLevel::WgcWindow:
      return "wgc-window";
    case CaptureLevel::GdiDesktop:
      return "gdi";
    case CaptureLevel::X11Shm:
      return "x11-shm";
  }
  return "unknown";
}

struct Options {
  std::wstring level{L"gdi"};
  std::wstring motion{L"full"};
  int frames{120};
  int out_width{1080};
  int bitrate_kbps{1200};
  bool paced{false};
  bool encode{true};
  bool scale{true};
  bool send{true};
  bool stimulus_only{false};
  bool bitblt_split{false};
  bool scale_split{false};
  // GPU 缩放 vs CPU 缩放的孤立对照（不需要 DWM 出帧，锁屏时也能跑）。
  bool gpu_scale_split{false};
  // 把裁剪/缩放交给捕获后端（GPU 快路）。默认关，见文件头的说明。
  bool gpu_scale{false};
  // 只抓这一块（源像素）。宽或高为 0 = 整屏。
  SourceRegion region{};
  // 第一帧的最终像素写到这个 BMP（跨进程比对 GPU 缩放与 CPU 缩放的内容）。
  std::wstring dump_bmp;
  // --like-host：把宿主 pump_video 在缩放之后、编码之前做的两件串行工作也做上
  // （静止判定、弱链路下的文字保护）。不做这一步，探针量到的只是「抓屏+缩放+编码」，
  // 而真机那轮的 T 里还压着这两跳 —— 少了它们就无法回答「为什么 28ms 的管线会掉到 15fps」。
  bool like_host{false};
  bool text_protect{false};
};

// ---------------------------------------------------------------------------
// 回环 TCP：只回答「发送这一跳要多久」，不复制 transport::SendQueue
// ---------------------------------------------------------------------------
class LoopbackSink {
 public:
  bool Start() {
    WSADATA data{};
    if (::WSAStartup(MAKEWORD(2, 2), &data) != 0) {
      return false;
    }
    wsa_started_ = true;
    listen_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_ == INVALID_SOCKET) {
      return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    address.sin_port = 0;  // 让系统分配，避免与别的线程抢固定端口
    if (::bind(listen_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
      return false;
    }
    if (::listen(listen_, 1) != 0) {
      return false;
    }
    int length = sizeof(address);
    if (::getsockname(listen_, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
      return false;
    }
    client_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client_ == INVALID_SOCKET) {
      return false;
    }
    if (::connect(client_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
      return false;
    }
    // 先 accept 再起读线程：读线程要读的是 accepted_，它在 accept 之前是 INVALID_SOCKET。
    accepted_ = ::accept(listen_, nullptr, nullptr);
    if (accepted_ == INVALID_SOCKET) {
      return false;
    }
    // 接收方单独一条线程，并且把发出的字节数记下来：「写出去没被读」与「写出去被读掉」
    // 在阻塞 socket 上差一个窗口的缓冲，只看 send 的返回值分不清。
    reader_ = std::thread([this]() {
      std::vector<char> buffer(64 * 1024);
      for (;;) {
        const int received = ::recv(accepted_, buffer.data(), static_cast<int>(buffer.size()), 0);
        if (received <= 0) {
          break;
        }
        received_.fetch_add(static_cast<std::uint64_t>(received));
      }
    });
    return true;
  }

  // 返回这一次阻塞写的字节数（失败 0），耗时由调用方计时。
  std::size_t Write(const void* data, std::size_t size) {
    if (client_ == INVALID_SOCKET || size == 0) {
      return 0;
    }
    const int sent = ::send(client_, static_cast<const char*>(data), static_cast<int>(size), 0);
    if (sent <= 0) {
      return 0;
    }
    return static_cast<std::size_t>(sent);
  }

  void Stop() {
    stop_.store(true);
    if (client_ != INVALID_SOCKET) {
      ::shutdown(client_, SD_BOTH);
      ::closesocket(client_);
      client_ = INVALID_SOCKET;
    }
    if (accepted_ != INVALID_SOCKET) {
      ::shutdown(accepted_, SD_BOTH);
      ::closesocket(accepted_);
      accepted_ = INVALID_SOCKET;
    }
    if (reader_.joinable()) {
      reader_.join();
    }
    if (listen_ != INVALID_SOCKET) {
      ::closesocket(listen_);
      listen_ = INVALID_SOCKET;
    }
    if (wsa_started_) {
      ::WSACleanup();
      wsa_started_ = false;
    }
  }

 private:
  SOCKET listen_{INVALID_SOCKET};
  SOCKET client_{INVALID_SOCKET};
  SOCKET accepted_{INVALID_SOCKET};
  std::thread reader_;
  std::atomic<bool> stop_{false};
  std::atomic<std::uint64_t> received_{0};
  bool wsa_started_{false};
};

// ---------------------------------------------------------------------------
// 激励子进程：把绘制成本留在被测进程之外
// ---------------------------------------------------------------------------
class StimulusChild {
 public:
  bool Spawn(const std::wstring& motion, int seconds) {
    wchar_t path[MAX_PATH] = {0};
    const DWORD length = ::GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
      return false;
    }
    std::wstring command_line = L"\"" + std::wstring(path) + L"\" --stimulus-only --motion " + motion +
                                L" --frames " + std::to_wstring(seconds);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (::CreateProcessW(nullptr, command_line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                         nullptr, &startup, &info) == FALSE) {
      return false;
    }
    process_ = info.hProcess;
    ::CloseHandle(info.hThread);
    return process_ != nullptr;
  }

  void Stop() {
    if (process_ != nullptr) {
      ::TerminateProcess(process_, 0);
      ::WaitForSingleObject(process_, 2000);
      ::CloseHandle(process_);
      process_ = nullptr;
    }
  }

 private:
  HANDLE process_{nullptr};
};

// 子进程本体：画到被父进程杀掉为止。
int RunStimulusOnly(const std::wstring& motion, int seconds) {
  nycdesk::hil_probe::StimulusWindow stimulus;
  bool started = false;
  if (motion == L"full") {
    // 铺满主屏：整屏每一个像素每 16ms 变一次 —— 这是「整屏都在动」的最坏形态，
    // 但激励进程自己要烧掉接近一颗核（每 16ms 填 2M 像素 + 8MB SetDIBitsToDevice）。
    // 与产品测量同机跑时这股 CPU 会挤占被测线程，所以另有 drag 这一档。
    started = stimulus.StartAt(::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN), 0, 0);
  } else if (motion == L"drag") {
    // 「拖窗口」的等价形态：一块接近全屏的窗在两处之间来回位移。内容不变、位置在变，
    // 所以激励进程几乎不烧 CPU（不重绘），而脏区同样是整屏 —— 与真机上拖目标窗口同源。
    const int screen_w = ::GetSystemMetrics(SM_CXSCREEN);
    const int screen_h = ::GetSystemMetrics(SM_CYSCREEN);
    started = stimulus.StartAt(screen_w - 160, screen_h - 160, 80, 80);
  } else if (motion == L"none") {
    // 静止：只让窗口出现一次，之后不再重绘（WGC/DXGI 应当一直 Timeout）。
    started = stimulus.StartAt(320, 240, 0, 0);
  } else {
    started = stimulus.Start(320, 240);
  }
  if (!started) {
    std::fprintf(stderr, "stimulus: 建窗失败\n");
    return 1;
  }
  const std::uint64_t deadline = NowUs() + static_cast<std::uint64_t>(seconds) * 1000000ull;
  while (NowUs() < deadline) {
    stimulus.Pump();
    SleepMs(1);
  }
  stimulus.Stop();
  return 0;
}

// ---------------------------------------------------------------------------
// GDI 微基准：同一块屏、同一时刻，CAPTUREBLT 与不带它的差价
// ---------------------------------------------------------------------------
void RunBitBltSplit(int frames, int width, int height) {
  HDC screen = ::GetDC(nullptr);
  if (screen == nullptr) {
    std::fprintf(stderr, "bitblt: GetDC 失败\n");
    return;
  }
  HDC memory = ::CreateCompatibleDC(screen);
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP bitmap = ::CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (memory == nullptr || bitmap == nullptr || bits == nullptr) {
    std::fprintf(stderr, "bitblt: 建表面失败\n");
    if (bitmap != nullptr) {
      ::DeleteObject(bitmap);
    }
    if (memory != nullptr) {
      ::DeleteDC(memory);
    }
    ::ReleaseDC(nullptr, screen);
    return;
  }
  HGDIOBJ previous = ::SelectObject(memory, bitmap);

  Samples plain;
  Samples capture_blt;
  for (int frame = 0; frame < frames; ++frame) {
    std::uint64_t started = NowUs();
    (void)::BitBlt(memory, 0, 0, width, height, screen, 0, 0, SRCCOPY);
    plain.Add(NowUs() - started);
    started = NowUs();
    (void)::BitBlt(memory, 0, 0, width, height, screen, 0, 0, SRCCOPY | CAPTUREBLT);
    capture_blt.Add(NowUs() - started);
  }

  ::SelectObject(memory, previous);
  ::DeleteObject(bitmap);
  ::DeleteDC(memory);
  ::ReleaseDC(nullptr, screen);

  std::fprintf(stderr, "gdi_bitblt size=%dx%d samples=%d srccopy_p50_ms=%.2f srccopy_p95_ms=%.2f "
                       "captureblt_p50_ms=%.2f captureblt_p95_ms=%.2f\n",
               width, height, frames, plain.P(50) / 1000.0, plain.P(95) / 1000.0,
               capture_blt.P(50) / 1000.0, capture_blt.P(95) / 1000.0);
}

// ---------------------------------------------------------------------------
// 缩放微基准：GdiFrameScaler 那一跳的成本拆成「滤波模式」与「源缓冲类型」两个因子
// ---------------------------------------------------------------------------
// 为什么要它：管线测量显示这一跳在 8.6~19ms 之间跳，而它做的是 1920×1080 → 1080×606 的
// 一次三倍下采样。两个可疑因子都能在这里单独量：
//   * 滤波模式：frame_scaler_gdi.cpp 强制 HALFTONE（区域平均，文字下采样后还能认）；
//     COLORONCOLOR 只丢像素、快得多，代价是高频内容糊成锯齿。
//   * 源缓冲类型：GDI 后端的源是 DIB section 的 bits，WGC 后端的源是 std::vector 的堆内存。
//     同一次 StretchDIBits 在这两种内存上差多少，决定了「换 WGC 之后缩放变慢」是不是真的。
void RunScaleSplit(int frames, int src_w, int src_h, int dst_w, int dst_h) {
  std::vector<std::uint32_t> heap(static_cast<std::size_t>(src_w) * static_cast<std::size_t>(src_h),
                                  0xFF6F9F3Fu);
  HDC screen = ::GetDC(nullptr);
  if (screen == nullptr) {
    std::fprintf(stderr, "scale: GetDC 失败\n");
    return;
  }
  // 源 #2：DIB section（与 GdiCapture 的 bits_ 同一类内存）。
  BITMAPINFO source_info = nycdesk::test_support::TopDownBgraInfo(src_w, src_h);
  void* source_bits = nullptr;
  HBITMAP source_bitmap = ::CreateDIBSection(screen, &source_info, DIB_RGB_COLORS, &source_bits, nullptr, 0);
  if (source_bitmap == nullptr || source_bits == nullptr) {
    std::fprintf(stderr, "scale: 源 DIB 建不起来\n");
    ::ReleaseDC(nullptr, screen);
    return;
  }
  std::memcpy(source_bits, heap.data(), heap.size() * sizeof(std::uint32_t));

  // 目的表面与 GdiFrameScaler 一致：一块 DIB section。
  HDC dest_dc = ::CreateCompatibleDC(screen);
  BITMAPINFO dest_info = nycdesk::test_support::TopDownBgraInfo(dst_w, dst_h);
  void* dest_bits = nullptr;
  HBITMAP dest_bitmap = ::CreateDIBSection(screen, &dest_info, DIB_RGB_COLORS, &dest_bits, nullptr, 0);
  if (dest_dc == nullptr || dest_bitmap == nullptr || dest_bits == nullptr) {
    std::fprintf(stderr, "scale: 目的表面建不起来\n");
    ::DeleteObject(source_bitmap);
    ::ReleaseDC(nullptr, screen);
    return;
  }
  HGDIOBJ previous = ::SelectObject(dest_dc, dest_bitmap);

  struct Case {
    const char* source;
    const void* bits;
    int mode;
    const char* mode_name;
  };
  const Case cases[] = {
      {"dib", source_bits, HALFTONE, "halftone"},
      {"heap", heap.data(), HALFTONE, "halftone"},
      {"dib", source_bits, COLORONCOLOR, "coloroncolor"},
      {"heap", heap.data(), COLORONCOLOR, "coloroncolor"},
  };
  for (const Case& item : cases) {
    ::SetStretchBltMode(dest_dc, item.mode);
    ::SetBrushOrgEx(dest_dc, 0, 0, nullptr);
    Samples elapsed;
    for (int frame = 0; frame < frames; ++frame) {
      const std::uint64_t started = NowUs();
      const int lines = ::StretchDIBits(dest_dc, 0, 0, dst_w, dst_h, 0, 0, src_w, src_h,
                                        item.bits, &source_info, DIB_RGB_COLORS, SRCCOPY);
      elapsed.Add(NowUs() - started);
      if (lines == 0) {
        break;
      }
    }
    std::fprintf(stderr, "gdi_scale src=%s mode=%s samples=%d p50_ms=%.2f p95_ms=%.2f\n",
                 item.source, item.mode_name, frames, elapsed.P(50) / 1000.0,
                 elapsed.P(95) / 1000.0);
  }

  ::SelectObject(dest_dc, previous);
  ::DeleteObject(dest_bitmap);
  ::DeleteDC(dest_dc);
  ::DeleteObject(source_bitmap);
  ::ReleaseDC(nullptr, screen);
}

// ---------------------------------------------------------------------------
// GPU 缩放 vs CPU 缩放：同一张源纹理，两条路各量一次，并逐像素比对内容
// ---------------------------------------------------------------------------
// 为什么不复用整条管线来量：管线的 capture 段里混着「等 DWM 出帧」，而锁屏/息屏时
// DWM 根本不出帧（实测 Acquire 连续 Timeout）—— 那会把一次纯运算的对照变成一个
// 环境问题。这里自己造一块 1920×1080 的源纹理，量的是**这一跳本身**：
//   cpu —— StagingReader 整帧读回（8.3MB）+ GdiFrameScaler 的 HALFTONE 重采样；
//   gpu —— D3dFrameDownscaler（视频处理器 Blt）到目标纹理 + 只读回目标尺寸（2.6MB）。
// 两者都跑产品里的同一份实现，探针不重写任何像素代码。
//
// 「内容对不对」也在这里回答：没有视觉能力时，只能靠与 CPU 路径的逐像素差。
// 视频处理器若把源矩形搞错一格、或做了 limited-range 色彩转换，差值会立刻暴露
// （mean_abs_diff 从个位数跳到几十）。1:1 裁剪另有一条**必须为 0** 的判据。
int RunGpuScaleSplit(int frames, int src_w, int src_h, int dst_w, int dst_h) {
  using namespace nycdesk;
  using nycdesk::media::FrameBuffer;
  using nycdesk::media::GdiFrameScaler;
  using nycdesk::media::SourceRegion;
  using nycdesk::media::win::CreateDeviceBundle;
  using nycdesk::media::win::D3dFrameDownscaler;
  using nycdesk::media::win::DeviceBundle;
  using nycdesk::media::win::FrameLayout;
  using Microsoft::WRL::ComPtr;
  using nycdesk::media::win::StagingReader;

  DeviceBundle bundle;
  const Status device_status = CreateDeviceBundle(-1, &bundle);
  if (!IsOk(device_status) || bundle.device == nullptr) {
    std::fprintf(stderr, "gpu_scale_split: 建 D3D11 设备失败（%s）\n", StatusName(device_status));
    return 1;
  }

  // 源：与编解码探针**同一份**图案生成器（pattern.hpp），不在这里另写一套像素。
  std::vector<std::uint8_t> pattern;
  if (!nycdesk::hil_probe::MakePatternFrame(src_w, src_h, 0, &pattern)) {
    std::fprintf(stderr, "gpu_scale_split: 图案生成失败 %dx%d\n", src_w, src_h);
    return 1;
  }
  D3D11_TEXTURE2D_DESC src_desc{};
  src_desc.Width = static_cast<UINT>(src_w);
  src_desc.Height = static_cast<UINT>(src_h);
  src_desc.MipLevels = 1;
  src_desc.ArraySize = 1;
  src_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  src_desc.SampleDesc.Count = 1;
  src_desc.Usage = D3D11_USAGE_DEFAULT;
  src_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA init{};
  init.pSysMem = pattern.data();
  init.SysMemPitch = static_cast<UINT>(src_w) * 4u;
  ComPtr<ID3D11Texture2D> source;
  HRESULT hr = bundle.device->CreateTexture2D(&src_desc, &init, source.ReleaseAndGetAddressOf());
  if (FAILED(hr) || source == nullptr) {
    std::fprintf(stderr, "gpu_scale_split: 建源纹理失败（hr=0x%08lX）\n", static_cast<unsigned long>(hr));
    return 1;
  }

  StagingReader reader;
  GdiFrameScaler scaler;
  D3dFrameDownscaler gpu;
  StagingReader gpu_reader;
  std::vector<std::uint8_t> cpu_pixels;
  std::vector<std::uint8_t> gpu_pixels;
  FrameLayout cpu_layout{};
  FrameLayout gpu_layout{};
  FrameBuffer cpu_scaled{};

  Samples readback;
  Samples cpu_scale;
  Samples gpu_blt;
  Samples gpu_readback;
  Status gpu_status = Status::Ok;
  for (int frame = 0; frame < frames; ++frame) {
    std::uint64_t started = NowUs();
    const Status read = reader.Read(bundle.device.Get(), bundle.context.Get(), source.Get(), &cpu_pixels,
                                    &cpu_layout);
    readback.Add(NowUs() - started);
    if (!IsOk(read)) {
      std::fprintf(stderr, "gpu_scale_split: 整帧读回失败（%s）\n", StatusName(read));
      return 1;
    }
    started = NowUs();
    const Status scaled = scaler.Scale(cpu_pixels.data(), cpu_layout.width, cpu_layout.height, cpu_layout.stride,
                                       SourceRegion::Full(cpu_layout.width, cpu_layout.height),
                                       static_cast<std::uint32_t>(dst_w), static_cast<std::uint32_t>(dst_h),
                                       &cpu_scaled);
    cpu_scale.Add(NowUs() - started);
    if (!IsOk(scaled) || cpu_scaled.data == nullptr) {
      std::fprintf(stderr, "gpu_scale_split: CPU 缩放失败（%s）\n", StatusName(scaled));
      return 1;
    }

    started = NowUs();
    ComPtr<ID3D11Texture2D> downscaled;
    const RECT full{0, 0, static_cast<LONG>(src_w), static_cast<LONG>(src_h)};
    gpu_status = gpu.Scale(bundle.device.Get(), bundle.context.Get(), source.Get(), full,
                           static_cast<std::uint32_t>(dst_w), static_cast<std::uint32_t>(dst_h),
                           downscaled.GetAddressOf());
    gpu_blt.Add(NowUs() - started);
    if (!IsOk(gpu_status)) {
      break;  // 一次性判定：要么这台机器的视频处理器能用，要么不能
    }
    started = NowUs();
    const Status gpu_read = gpu_reader.Read(bundle.device.Get(), bundle.context.Get(), downscaled.Get(),
                                            &gpu_pixels, &gpu_layout);
    gpu_readback.Add(NowUs() - started);
    if (!IsOk(gpu_read)) {
      std::fprintf(stderr, "gpu_scale_split: GPU 输出读回失败（%s）\n", StatusName(gpu_read));
      return 1;
    }
  }

  std::fprintf(stderr, "gpu_scale_split src=%dx%d dst=%dx%d frames=%d gpu_status=%s\n", src_w, src_h, dst_w,
               dst_h, frames, StatusName(gpu_status));
  std::fprintf(stderr, "cpu_readback p50_ms=%.2f p95_ms=%.2f cpu_scale p50_ms=%.2f p95_ms=%.2f\n",
               readback.P(50) / 1000.0, readback.P(95) / 1000.0, cpu_scale.P(50) / 1000.0,
               cpu_scale.P(95) / 1000.0);
  std::fprintf(stderr, "gpu_blt p50_ms=%.2f p95_ms=%.2f gpu_readback p50_ms=%.2f p95_ms=%.2f\n",
               gpu_blt.P(50) / 1000.0, gpu_blt.P(95) / 1000.0, gpu_readback.P(50) / 1000.0,
               gpu_readback.P(95) / 1000.0);

  if (IsOk(gpu_status) && gpu_layout.width == cpu_scaled.width && gpu_layout.height == cpu_scaled.height) {
    // 内容比对：只比 BGR 三通道（A 在两条路上都可能被重写成 0/255，与画面无关）。
    std::uint64_t total = 0;
    std::uint64_t max_diff = 0;
    std::uint64_t sum_b = 0;
    std::uint64_t sum_g = 0;
    std::uint64_t sum_r = 0;
    std::uint64_t sum_b_cpu = 0;
    for (std::uint32_t y = 0; y < gpu_layout.height; ++y) {
      const std::uint8_t* cpu_row = cpu_scaled.data + static_cast<std::size_t>(y) * cpu_scaled.stride;
      const std::uint8_t* gpu_row = gpu_pixels.data() + static_cast<std::size_t>(y) * gpu_layout.stride;
      for (std::uint32_t x = 0; x < gpu_layout.width; ++x) {
        for (int channel = 0; channel < 3; ++channel) {
          const std::uint8_t a = cpu_row[static_cast<std::size_t>(x) * 4u + static_cast<std::size_t>(channel)];
          const std::uint8_t b = gpu_row[static_cast<std::size_t>(x) * 4u + static_cast<std::size_t>(channel)];
          const std::uint64_t diff = (a > b) ? static_cast<std::uint64_t>(a - b) : static_cast<std::uint64_t>(b - a);
          total += diff;
          if (diff > max_diff) {
            max_diff = diff;
          }
        }
        sum_b += gpu_row[static_cast<std::size_t>(x) * 4u];
        sum_g += gpu_row[static_cast<std::size_t>(x) * 4u + 1u];
        sum_r += gpu_row[static_cast<std::size_t>(x) * 4u + 2u];
        sum_b_cpu += cpu_row[static_cast<std::size_t>(x) * 4u];
      }
    }
    const double samples = static_cast<double>(gpu_layout.width) * static_cast<double>(gpu_layout.height) * 3.0;
    const std::uint64_t pixels = static_cast<std::uint64_t>(gpu_layout.width) * gpu_layout.height;
    std::fprintf(stderr,
                 "gpu_vs_cpu mean_abs_diff=%.3f max_abs_diff=%llu mean_b=%.1f mean_g=%.1f mean_r=%.1f "
                 "mean_b_cpu=%.1f\n",
                 static_cast<double>(total) / samples, static_cast<unsigned long long>(max_diff),
                 static_cast<double>(sum_b) / static_cast<double>(pixels),
                 static_cast<double>(sum_g) / static_cast<double>(pixels),
                 static_cast<double>(sum_r) / static_cast<double>(pixels),
                 static_cast<double>(sum_b_cpu) / static_cast<double>(pixels));
  }

  // 1:1 裁剪的精确性：ReadRegion 与「整帧读回后自己 memcpy 同一块」必须逐字节相同。
  // 判据是 0 —— 1:1 模式的验收要求逐像素一致（interfaces.hpp 的 FrameScaler 契约）。
  const std::uint32_t crop_w = 1080;
  const std::uint32_t crop_h = 606;
  const std::uint32_t crop_x = 100;
  const std::uint32_t crop_y = 100;
  std::vector<std::uint8_t> cropped;
  FrameLayout cropped_layout{};
  const RECT box{static_cast<LONG>(crop_x), static_cast<LONG>(crop_y), static_cast<LONG>(crop_x + crop_w),
                 static_cast<LONG>(crop_y + crop_h)};
  const Status crop_status =
      reader.ReadRegion(bundle.device.Get(), bundle.context.Get(), source.Get(), box, &cropped, &cropped_layout);
  std::uint64_t mismatched = 0;
  std::uint64_t compared = 0;
  if (IsOk(crop_status) && !cpu_pixels.empty()) {
    for (std::uint32_t y = 0; y < crop_h; ++y) {
      const std::uint8_t* src_row = cpu_pixels.data() + static_cast<std::size_t>(crop_y + y) * cpu_layout.stride +
                                    static_cast<std::size_t>(crop_x) * 4u;
      const std::uint8_t* crop_row = cropped.data() + static_cast<std::size_t>(y) * cropped_layout.stride;
      for (std::uint32_t byte = 0; byte < crop_w * 4u; ++byte) {
        ++compared;
        if (src_row[byte] != crop_row[byte]) {
          ++mismatched;
        }
      }
    }
  }
  std::fprintf(stderr, "crop_exact status=%s out=%ux%u compared_bytes=%llu mismatched_bytes=%llu\n",
               StatusName(crop_status), cropped_layout.width, cropped_layout.height,
               static_cast<unsigned long long>(compared), static_cast<unsigned long long>(mismatched));

  std::printf("{\"probe\":\"gpu_scale_split\",\"src\":\"%dx%d\",\"dst\":\"%dx%d\",\"frames\":%d,"
              "\"gpu_status\":\"%s\",\"cpu_readback_p50_us\":%.0f,\"cpu_readback_p95_us\":%.0f,"
              "\"cpu_scale_p50_us\":%.0f,\"cpu_scale_p95_us\":%.0f,\"gpu_blt_p50_us\":%.0f,"
              "\"gpu_blt_p95_us\":%.0f,\"gpu_readback_p50_us\":%.0f,\"gpu_readback_p95_us\":%.0f,"
              "\"crop_mismatched_bytes\":%llu}\n",
              src_w, src_h, dst_w, dst_h, frames, StatusName(gpu_status), readback.P(50), readback.P(95),
              cpu_scale.P(50), cpu_scale.P(95), gpu_blt.P(50), gpu_blt.P(95), gpu_readback.P(50),
              gpu_readback.P(95), static_cast<unsigned long long>(mismatched));
  std::fflush(stdout);
  scaler.Shutdown();
  return 0;
}

CaptureLevel ParseLevel(const std::wstring& name) {  if (name == L"wgc-display") {
    return CaptureLevel::WgcDisplay;
  }
  if (name == L"dxgi") {
    return CaptureLevel::DxgiDuplication;
  }
  if (name == L"wgc-window") {
    return CaptureLevel::WgcWindow;
  }
  return CaptureLevel::GdiDesktop;
}

// ---------------------------------------------------------------------------
// 主测量
// ---------------------------------------------------------------------------
int RunPipeline(const Options& options) {
  const CaptureLevel level = ParseLevel(options.level);
  MediaEngine* engine = nullptr;
  Status status = nycdesk::media::CreateMediaEngine(&engine);
  if (!IsOk(status) || engine == nullptr) {
    std::fprintf(stderr, "CreateMediaEngine 失败：%s\n", StatusName(status));
    return 1;
  }
  MediaConfig config;
  config.max_width = 1920;
  config.max_height = 1080;
  config.max_fps = 30;
  status = engine->Init(config);
  if (!IsOk(status)) {
    std::fprintf(stderr, "MediaEngine::Init 失败：%s\n", StatusName(status));
    return 1;
  }
  const std::vector<nycdesk::DisplayInfo> displays = engine->capture().EnumerateDisplays();
  if (displays.empty()) {
    std::fprintf(stderr, "没有一块屏可抓（EnumerateDisplays 为空）\n");
    return 1;
  }
  const nycdesk::DisplayInfo& display = displays.front();

  nycdesk::media::CaptureRequest request;
  request.preferred = level;
  request.display_id = display.id;
  request.max_fps = 30;
  request.allow_cursor = true;
  status = engine->capture().Init(request);
  if (!IsOk(status)) {
    std::fprintf(stderr, "capture Init 失败：level=%s status=%s（看上面 capture_diag 的原始 HRESULT）\n",
                 LevelArg(level).c_str(), StatusName(status));
    return 1;
  }

  FrameScaler* scaler = engine->scaler();
  // 源矩形（--region）与目标尺寸（--out-width）合成一份「想要什么几何」。
  // 默认两者都是整屏原尺寸 = 改前行为。
  SourceRegion region = options.region;
  if (region.width == 0 || region.height == 0) {
    region = SourceRegion::Full(display.width, display.height);
  }
  std::uint32_t dst_w = region.width;
  std::uint32_t dst_h = region.height;
  if (options.scale && options.out_width > 0) {
    dst_w = static_cast<std::uint32_t>(options.out_width);
    dst_h = static_cast<std::uint32_t>((static_cast<std::uint64_t>(region.height) * dst_w) / region.width);
    dst_w &= ~1u;  // 偶数：编码器与 NV12 转换都要求
    dst_h &= ~1u;
  }
  const bool want_resample = !region.IsFull(display.width, display.height) || dst_w != region.width ||
                             dst_h != region.height;

  // 把几何下推给捕获后端：后端答应了就按它的宽高交帧（缩放发生在 GPU 上、成本记在
  // capture 段里）；不答应就照旧拿整帧、在 CPU 上缩。
  bool geometry_accepted = false;
  if (options.gpu_scale) {
    const FrameGeometry geometry{region, dst_w, dst_h};
    const Status requested = engine->capture().SetFrameGeometry(geometry);
    geometry_accepted = IsOk(requested);
    std::fprintf(stderr, "frame_geometry gpu_scale=1 region=%ux%u+%u+%u dst=%ux%u accepted=%d status=%s\n",
                 region.width, region.height, region.x, region.y, dst_w, dst_h,
                 geometry_accepted ? 1 : 0, StatusName(requested));
  }

  VideoEncoder* encoder = nullptr;
  if (options.encode) {
    EncoderConfig encoder_config;
    encoder_config.width = static_cast<std::uint16_t>(dst_w);
    encoder_config.height = static_cast<std::uint16_t>(dst_h);
    encoder_config.fps = 30;
    encoder_config.target_bitrate_kbps = static_cast<std::uint32_t>(options.bitrate_kbps);
    encoder_config.max_bitrate_kbps = static_cast<std::uint32_t>(options.bitrate_kbps) * 3u / 2u;
    encoder_config.keyframe_interval = 60;
    status = nycdesk::media::CreateVideoEncoder(encoder_config, &encoder);
    if (!IsOk(status) || encoder == nullptr) {
      std::fprintf(stderr, "CreateVideoEncoder 失败：%s\n", StatusName(status));
      return 1;
    }
  }

  LoopbackSink sink;
  const bool do_send = options.send && sink.Start();
  if (options.send && !do_send) {
    std::fprintf(stderr, "回环 TCP 起不来，发送这一跳记为 0\n");
  }

  std::fprintf(stderr,
               "frame_pipeline level=%s motion=%ls src=%ux%u dst=%ux%u scale=%d like_host=%d "
               "text_protect=%d encode=%d send=%d paced=%d frames=%d\n",
               LevelArg(level).c_str(), options.motion.c_str(), display.width, display.height, dst_w, dst_h,
               want_resample ? 1 : 0, options.like_host ? 1 : 0, options.text_protect ? 1 : 0,
               options.encode ? 1 : 0, do_send ? 1 : 0, options.paced ? 1 : 0, options.frames);
  std::fprintf(stderr, "frame_region src=%ux%u region=%ux%u+%u+%u want_resample=%d gpu_scale=%d\n",
               display.width, display.height, region.width, region.height, region.x, region.y,
               want_resample ? 1 : 0, options.gpu_scale ? 1 : 0);

  Samples capture;
  Samples scale;
  Samples change;
  Samples text;
  Samples encode;
  Samples send;
  Samples period;
  nycdesk::media::FrameChangeDetector change_detector;
  nycdesk::media::TextMask text_mask;
  const nycdesk::media::TextMaskConfig text_config{};
  nycdesk::media::RegionFilterConfig filter_config;
  filter_config.text_sharpen = 1;  // 自动档的半强度（host_runner 的 text_protect auto 用 1）
  std::uint64_t timeouts = 0;
  // 捕获后端直接交出目标几何的帧数：0 表示这一轮走的是「整帧读回 + CPU 缩放」（改前行为）。
  std::uint64_t capture_geometry_frames = 0;
  std::uint64_t packets = 0;
  std::uint64_t bytes = 0;
  std::uint64_t keyframes = 0;

  // 与 host_runner.cpp:1271-1278 同一条节拍规则：到点才取；错过就按当前时刻重新起算（不追帧）。
  // 刻意照抄这三行而不是「等价改写」：这一探针要回答的就是这套规则的产物。
  const std::uint64_t interval_us = 33333;
  std::uint64_t next_frame_us = NowUs();
  std::uint64_t last_acquire_us = 0;

  FrameBuffer scaled_frame{};
  int produced = 0;
  while (produced < options.frames) {
    if (options.paced) {
      std::uint64_t now_us = NowUs();
      while (now_us < next_frame_us) {
        SleepMs(1);
        now_us = NowUs();
      }
      next_frame_us += interval_us;
      if (next_frame_us <= now_us) {
        next_frame_us = now_us + interval_us;
      }
    }

    FrameBuffer frame{};
    std::uint64_t started = NowUs();
    status = engine->capture().Acquire(&frame);
    const std::uint64_t capture_us = NowUs() - started;
    if (status == nycdesk::Status::Timeout) {
      ++timeouts;
      SleepMs(1);
      continue;
    }
    if (!IsOk(status) || frame.data == nullptr) {
      std::fprintf(stderr, "Acquire 失败：%s（已产出 %d 帧）\n", StatusName(status), produced);
      break;
    }
    const std::uint64_t acquired_us = NowUs();
    if (last_acquire_us != 0) {
      period.Add(acquired_us - last_acquire_us);
    }
    last_acquire_us = acquired_us;
    capture.Add(capture_us);

    const std::uint8_t* pixels = frame.data;
    std::uint32_t stride = frame.stride;
    std::uint32_t width = frame.width;
    std::uint32_t height = frame.height;
    // 「拿到的就是目标几何」= 捕获后端已经把裁剪/缩放做完了（这一跳的 CPU 成本为零，
    // GPU 成本在 capture 段里）。判据只看**帧自己**的宽高，不看请求的返回码 ——
    // 那是两层之间唯一不可能漂移的事实。
    if (width == dst_w && height == dst_h) {
      // 只有「本来需要重采样」时，帧已经是目标尺寸才说明这一跳是捕获后端做的；
      // 整帧原尺寸那一路本来就等于目标，计进去会把「什么都没做」报成快路命中。
      if (want_resample) {
        ++capture_geometry_frames;
      }
    } else if (want_resample && scaler != nullptr) {
      started = NowUs();
      const Status scaled = scaler->Scale(frame.data, frame.width, frame.height, frame.stride, region,
                                          dst_w, dst_h, &scaled_frame);
      scale.Add(NowUs() - started);
      if (IsOk(scaled) && scaled_frame.data != nullptr) {
        pixels = scaled_frame.data;
        stride = scaled_frame.stride;
        width = scaled_frame.width;
        height = scaled_frame.height;
      }
    }
    if (!options.dump_bmp.empty() && produced == 0) {
      // 跨进程比对用：把**最终**像素（缩完、锐化前）落成 BMP，另一个进程跑另一条路径，
      // 两次内容相同时逐像素比才有意义（激励用 --motion none 保证两轮画面一致）。
      const std::size_t dump_bytes = static_cast<std::size_t>(stride) * height;
      if (BmpWriteBgra32(options.dump_bmp.c_str(), pixels, dump_bytes, static_cast<int>(width),
                         static_cast<int>(height))) {
        std::fprintf(stderr, "dump_bmp path=%ls %ux%u\n", options.dump_bmp.c_str(), width, height);
      } else {
        std::fprintf(stderr, "dump_bmp 写失败：%ls\n", options.dump_bmp.c_str());
      }
    }

    if (options.like_host) {
      started = NowUs();
      (void)change_detector.Analyze(pixels, width, height, stride);
      change_detector.Commit();
      change.Add(NowUs() - started);
      if (options.text_protect) {
        // 只改「这一帧就要送进编码器」的那块缓冲：与 host_runner 一样，缩放后的帧归缩放后端所有，
        // 下一帧 Scale 会整块覆盖，所以原地处理不会逐帧叠加。
        std::uint8_t* mutable_pixels = (pixels == scaled_frame.data) ? scaled_frame.data : frame.data;
        started = NowUs();
        nycdesk::media::DetectText(mutable_pixels, width, height, stride, text_config, &text_mask);
        (void)nycdesk::media::ApplyRegionFilter(text_mask, filter_config, mutable_pixels, width, height,
                                                stride);
        text.Add(NowUs() - started);
      }
    }

    if (encoder != nullptr) {
      const std::size_t frame_bytes = static_cast<std::size_t>(stride) * static_cast<std::size_t>(height);
      const std::uint64_t pts_us = static_cast<std::uint64_t>(produced) * interval_us;
      started = NowUs();
      Status encoded = encoder->Encode(MakeSpan(pixels, frame_bytes), stride, pts_us);
      for (int retry = 0; encoded == nycdesk::Status::Busy && retry < 100; ++retry) {
        SleepMs(1);
        encoded = encoder->Encode(MakeSpan(pixels, frame_bytes), stride, pts_us);
      }
      encode.Add(NowUs() - started);
      if (!IsOk(encoded)) {
        std::fprintf(stderr, "Encode 失败：%s\n", StatusName(encoded));
      }
    }
    engine->capture().Release(&frame);
    ++produced;

    // 发送：把这一拍排出的包写进回环 socket。编码器有一帧流水线延迟，包可能晚一拍才出来，
    // 所以计时归到「真正写出它的那一拍」。
    if (do_send) {
      for (;;) {
        EncodedPacket packet{};
        if (encoder == nullptr || encoder->TakePacket(&packet) != nycdesk::Status::Ok) {
          break;
        }
        const std::uint64_t write_started = NowUs();
        (void)sink.Write(packet.data, packet.size);
        send.Add(NowUs() - write_started);
        ++packets;
        bytes += packet.size;
        if (packet.keyframe) {
          ++keyframes;
        }
      }
    }
  }

  const double capture_p50 = capture.P(50) / 1000.0;
  const double capture_p95 = capture.P(95) / 1000.0;
  const double scale_p50 = scale.P(50) / 1000.0;
  const double scale_p95 = scale.P(95) / 1000.0;
  const double change_p50 = change.P(50) / 1000.0;
  const double change_p95 = change.P(95) / 1000.0;
  const double text_p50 = text.P(50) / 1000.0;
  const double text_p95 = text.P(95) / 1000.0;
  const double encode_p50 = encode.P(50) / 1000.0;
  const double encode_p95 = encode.P(95) / 1000.0;
  const double send_p50 = send.P(50) / 1000.0;
  const double send_p95 = send.P(95) / 1000.0;
  const double period_p50 = period.P(50) / 1000.0;
  const double period_p95 = period.P(95) / 1000.0;
  // 串行总和用 p50 相加：宿主那条链路里四段是**串行**的，天花板 = 1/Σp50。
  const double sum_p50 = capture_p50 + scale_p50 + change_p50 + text_p50 + encode_p50 + send_p50;
  const double fps_ceiling = sum_p50 > 0.0 ? 1000.0 / sum_p50 : 0.0;

  std::fprintf(stderr,
               "stage_p50_ms capture=%.2f scale=%.2f change=%.2f text=%.2f encode=%.2f send=%.2f "
               "sum=%.2f -> ceiling=%.1f fps\n",
               capture_p50, scale_p50, change_p50, text_p50, encode_p50, send_p50, sum_p50,
               fps_ceiling);
  std::fprintf(stderr,
               "stage_p95_ms capture=%.2f scale=%.2f change=%.2f text=%.2f encode=%.2f send=%.2f\n",
               capture_p95, scale_p95, change_p95, text_p95, encode_p95, send_p95);
  std::fprintf(stderr, "scale_path=%s frames=%d geometry_frames=%llu cpu_scaled=%zu\n",
               capture_geometry_frames > 0 ? "capture" : (scale.us.empty() ? "none" : "cpu"), produced,
               static_cast<unsigned long long>(capture_geometry_frames), scale.us.size());
  std::fprintf(stderr, "period p50_ms=%.2f p95_ms=%.2f timeouts=%llu packets=%llu bytes=%llu keyframes=%llu\n",
               period_p50, period_p95, static_cast<unsigned long long>(timeouts),
               static_cast<unsigned long long>(packets), static_cast<unsigned long long>(bytes),
               static_cast<unsigned long long>(keyframes));
  std::printf(
      "{\"probe\":\"frame_pipeline\",\"level\":\"%s\",\"motion\":\"%ls\",\"paced\":%d,\"frames\":%d,"
      "\"src\":\"%ux%u\",\"dst\":\"%ux%u\",\"capture_p50_us\":%.0f,\"capture_p95_us\":%.0f,"
      "\"scale_p50_us\":%.0f,\"scale_p95_us\":%.0f,\"change_p50_us\":%.0f,\"change_p95_us\":%.0f,"
      "\"text_p50_us\":%.0f,\"text_p95_us\":%.0f,\"encode_p50_us\":%.0f,\"encode_p95_us\":%.0f,"
      "\"send_p50_us\":%.0f,\"send_p95_us\":%.0f,\"sum_p50_us\":%.0f,\"ceiling_fps\":%.1f,"
      "\"period_p50_us\":%.0f,\"period_p95_us\":%.0f,\"timeouts\":%llu,\"packets\":%llu,"
      "\"bytes\":%llu,\"keyframes\":%llu,\"geometry_frames\":%llu,\"gpu_scale\":%d}\n",
      LevelArg(level).c_str(), options.motion.c_str(), options.paced ? 1 : 0, produced, display.width,
      display.height, dst_w, dst_h, capture.P(50), capture.P(95), scale.P(50), scale.P(95),
      change.P(50), change.P(95), text.P(50), text.P(95), encode.P(50), encode.P(95), send.P(50),
      send.P(95), sum_p50 * 1000.0, fps_ceiling,
      period.P(50), period.P(95), static_cast<unsigned long long>(timeouts),
      static_cast<unsigned long long>(packets), static_cast<unsigned long long>(bytes),
      static_cast<unsigned long long>(keyframes), static_cast<unsigned long long>(capture_geometry_frames),
      options.gpu_scale ? 1 : 0);
  std::fflush(stdout);

  if (encoder != nullptr) {
    encoder->Shutdown();
    delete encoder;
  }
  sink.Stop();
  (void)engine->Stop();
  delete engine;
  return 0;
}

void PrintUsage() {
  std::fprintf(stderr,
               "用法：\n"
               "  frame_pipeline_probe --level gdi|wgc-display|dxgi --motion full|local|none [--paced]\n"
               "                       [--frames N] [--out-width W] [--bitrate K] [--no-encode] [--no-send]\n"
               "  frame_pipeline_probe --bitblt-split|--scale-split [--frames N]\n"
               "  frame_pipeline_probe --level wgc-display --gpu-scale [--region x,y,w,h] [--out-width W]\n"
               "                       [--dump-bmp <路径>]\n");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  ::SetConsoleOutputCP(CP_UTF8);

  Options options;
  for (int index = 1; index < argc; ++index) {
    const std::wstring argument = argv[index];
    const bool has_next = (index + 1) < argc;
    if (argument == L"--level" && has_next) {
      options.level = argv[++index];
    } else if (argument == L"--motion" && has_next) {
      options.motion = argv[++index];
    } else if (argument == L"--frames" && has_next) {
      options.frames = ProbeIntArg(argv[++index], options.frames, false);
    } else if (argument == L"--out-width" && has_next) {
      options.out_width = ProbeIntArg(argv[++index], options.out_width, true);
    } else if (argument == L"--bitrate" && has_next) {
      options.bitrate_kbps = ProbeIntArg(argv[++index], options.bitrate_kbps, false);
    } else if (argument == L"--paced") {
      options.paced = true;
    } else if (argument == L"--no-encode") {
      options.encode = false;
    } else if (argument == L"--no-send") {
      options.send = false;
    } else if (argument == L"--no-scale" || argument == L"--out-width-0") {
      options.scale = false;
    } else if (argument == L"--like-host") {
      options.like_host = true;
    } else if (argument == L"--text-protect") {
      options.like_host = true;
      options.text_protect = true;
    } else if (argument == L"--bitblt-split") {
      options.bitblt_split = true;
    } else if (argument == L"--scale-split") {
      options.scale_split = true;
    } else if (argument == L"--gpu-scale-split") {
      options.gpu_scale_split = true;
    } else if (argument == L"--gpu-scale") {
      options.gpu_scale = true;
    } else if (argument == L"--region" && has_next) {
      const std::wstring text = argv[++index];
      unsigned x = 0;
      unsigned y = 0;
      unsigned w = 0;
      unsigned h = 0;
      if (::swscanf_s(text.c_str(), L"%u,%u,%u,%u", &x, &y, &w, &h) != 4 || w == 0 || h == 0) {
        std::fprintf(stderr, "--region 要写成 x,y,w,h（宽高不能为 0）：%ls\n", text.c_str());
        return 2;
      }
      options.region = SourceRegion{x, y, w, h};
    } else if (argument == L"--dump-bmp" && has_next) {
      options.dump_bmp = argv[++index];
    } else if (argument == L"--stimulus-only") {
      options.stimulus_only = true;
      // 子进程复用 --frames 传「活多少秒」：一个探针不该为同一件事再造一个参数。
    } else {
      ProbeReportUnknownArgument(argument);
      PrintUsage();
      return 2;
    }
  }

  if (options.stimulus_only) {
    return RunStimulusOnly(options.motion, options.frames);
  }

  StimulusChild stimulus;
  const bool spawned = stimulus.Spawn(options.motion, options.frames / 10 + 20);
  if (!spawned) {
    std::fprintf(stderr, "激励子进程起不来：本次测量的画面是静止的（WGC/DXGI 会大量 Timeout）\n");
  } else {
    SleepMs(700);  // 让窗口真正上屏并开始重绘
  }

  int result = 0;
  if (options.bitblt_split) {
    RunBitBltSplit(options.frames, ::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN));
    result = 0;
  } else if (options.gpu_scale_split) {
    result = RunGpuScaleSplit(options.frames, ::GetSystemMetrics(SM_CXSCREEN),
                              ::GetSystemMetrics(SM_CYSCREEN), 1080, 606);
  } else if (options.scale_split) {
    RunScaleSplit(options.frames, ::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN), 1080,
                  606);
    result = 0;
  } else {
    result = RunPipeline(options);
  }

  stimulus.Stop();
  return result;
}
