// X11 捕获后端实现（Xlib 只出现在本文件里，见 x11_capture.hpp 的隔离理由）。
//
// 三条实现要点：
//   1. 源坐标一律用**根窗口原始坐标**（MonitorGeometry 未平移的版本）：wire 上的 Display
//      已经把主屏挪到 (0,0)（见 display_enum.hpp），但 XGetImage 的源坐标必须是 X 的真实坐标，
//      拿平移后的值去抓会抓错区域 —— 副屏在主屏左边时表现为「抓下来的全是主屏内容」。
//   2. 像素格式只接受 32bpp：X11 的 ZPixmap 在 little-endian 上就是 B,G,R,X 四字节，
//      直接对上 PixelFmt::BGRA8；8/16bpp 的调色板屏要走 colormap 解码，那是第二套色彩转换，
//      本层宁可能力显式不可用（NotSupported）也不猜。
//   3. SHM 段在 attach 成功后立刻 IPC_RMID：段会在最后一个 detach 时自动销毁，
//      进程即便异常退出也不会在系统里留共享内存（测试/长期运行机上这是硬要求）。

#include "x11_capture.hpp"

#include <sys/ipc.h>
#include <sys/shm.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>

#include <cstdlib>

#include "display_enum.hpp"
#include "nycdesk/common/clock.hpp"
#include "x11_display_opener.hpp"
#include "x11_internal.hpp"
#include "x11_io_guard.hpp"

namespace nycdesk {
namespace linux_media {

namespace {

// 测试可替换的「连 X」动作（nullptr = 真实 XOpenDisplay）。见 x11_display_opener.hpp。
std::atomic<DisplayOpener> g_display_opener{nullptr};

DisplayOpener CurrentDisplayOpener() {
  DisplayOpener opener = g_display_opener.load(std::memory_order_acquire);
  if (opener != nullptr) {
    return opener;
  }
  return []() { return XOpenDisplay(nullptr); };
}

// 瞬时故障的窗口实测可以到 1s 量级（WSLg 的 X 会整段拒绝连接，不是「连一下就恢复」）。
// 窗口短于故障时长，重试就只是装饰 —— 实测 3×40ms 的窗口对 1s 的故障完全无效。
// 6×250ms ≈ 1.5s 覆盖那个量级，同时仍让「X 真的没了」在有限时间内变成 IoError。
constexpr int kDefaultOpenAttempts = 6;
constexpr int kDefaultOpenDelayMs = 250;

// 重试窗口做成可配置：测试的负向用例要把等待压到最短（否则「X 不可用」这类用例白等 1.5s），
// 运维在慢机器上也可能想调长。解析失败时退回默认并说一句，不静默吞掉。
int ReadOpenEnv(const char* name, int fallback, int min, int max) {
  const char* raw = std::getenv(name);
  if (raw == nullptr || raw[0] == '\0') {
    return fallback;
  }
  char* end = nullptr;
  const long value = std::strtol(raw, &end, 10);
  if (end == raw || *end != '\0' || value < min || value > max) {
    std::fprintf(stderr, "x11_capture: %s=%s 无效（应在 %d..%d），用默认 %d\n", name, raw, min, max,
                 fallback);
    return fallback;
  }
  return static_cast<int>(value);
}

}  // namespace

// X server 会在**连接的那一瞬间**偶发拒绝：实测同一台机器上纯 `XOpenDisplay`+`XCloseDisplay`
// 300 次出现 2 次失败，且**立刻重试必成功**（登录窗口期、X server 刚起、显卡栈忙时都会这样）；
// 另有一次实测到的窗口连续拒绝约 1s。
// 一次瞬时失败不该等于「画面永远起不来」，所以这里有上限地重试；限次是为了让「X 真的没了」
// 仍在有限时间内变成 IoError，而不是把调用方挂在等待里。
//
// 为什么重试放在产品侧而不是测试侧：真实桌面上用户刚登录的那几秒就是这种窗口期，
// 用户点「连接」不该因为撞上它而失败；测试侧重试则会把这种瞬时性藏起来，看不见。
Display* OpenDisplayWithRetry(int attempts, int delay_ms, DisplayOpener opener) {
  if (attempts < 1) {
    attempts = 1;
  }
  int waited_ms = 0;
  for (int attempt = 1; attempt <= attempts; ++attempt) {
    Display* display = opener();
    if (display != nullptr) {
      if (attempt > 1) {
        std::fprintf(stderr, "x11_capture: XOpenDisplay 第 %d/%d 次成功（前 %d 次失败，累计等待 %d ms）\n",
                     attempt, attempts, attempt - 1, waited_ms);
      }
      return display;
    }
    std::fprintf(stderr, "x11_capture: XOpenDisplay 第 %d/%d 次失败%s\n", attempt, attempts,
                 attempt < attempts ? "，稍后重试" : "");
    if (attempt < attempts) {
      std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
      waited_ms += delay_ms;
    }
  }
  std::fprintf(stderr, "x11_capture: XOpenDisplay 放弃：共 %d 次尝试、累计等待 %d ms，DISPLAY 仍不可用\n",
               attempts, waited_ms);
  return nullptr;
}

Display* OpenDisplayWithEnvRetry() {
  const int attempts = ReadOpenEnv("NYCDESK_X11_OPEN_ATTEMPTS", kDefaultOpenAttempts, 1, 20);
  const int delay_ms = ReadOpenEnv("NYCDESK_X11_OPEN_DELAY_MS", kDefaultOpenDelayMs, 0, 2000);
  return OpenDisplayWithRetry(attempts, delay_ms, CurrentDisplayOpener());
}

Display* OpenDisplayOnce() { return CurrentDisplayOpener()(); }

ScopedDisplayOpener::ScopedDisplayOpener(DisplayOpener opener) noexcept {
  g_display_opener.store(opener, std::memory_order_release);
}

ScopedDisplayOpener::~ScopedDisplayOpener() {
  g_display_opener.store(nullptr, std::memory_order_release);
}

struct X11CaptureBackend::Impl {
  Display* display{nullptr};
  Window root{0};
  Visual* visual{nullptr};
  int screen{0};
  int depth{0};
  bool allow_shm{true};
  // 这条连接已经死过（X server 重启/消失）。死连接上不再发任何请求，也不再 XCloseDisplay：
  // 内部状态已经不可信，唯一安全的动作是丢掉指针、让下一次 Init 开一条新的。
  bool display_lost{false};
  std::uint64_t open_epoch{0};
  bool shm_active{false};
  XShmSegmentInfo shm{};
  XImage* shm_image{nullptr};
  MonitorGeometry target{};
  std::uint32_t display_id{0};
  std::uint32_t stride{0};
  std::vector<std::uint8_t> buffer;

  Status StartShm();
  void StopShm();
  void CloseLost();
  Status CopyImage(const XImage& image);
};

Status X11CaptureBackend::Impl::StartShm() {
  if (XShmQueryExtension(display) == 0) {
    return Status::NotSupported;
  }
  shm_image = XShmCreateImage(display, visual, depth, ZPixmap, nullptr, &shm, target.width, target.height);
  if (shm_image == nullptr) {
    return Status::Internal;
  }
  shm.shmid = shmget(IPC_PRIVATE, static_cast<std::size_t>(shm_image->bytes_per_line) * target.height,
                     IPC_CREAT | 0600);
  if (shm.shmid < 0) {
    XDestroyImage(shm_image);
    shm_image = nullptr;
    return Status::Internal;
  }
  shm_image->data = static_cast<char*>(shmat(shm.shmid, nullptr, 0));
  if (shm_image->data == reinterpret_cast<char*>(-1)) {
    shm_image->data = nullptr;
    XDestroyImage(shm_image);
    shm_image = nullptr;
    shmctl(shm.shmid, IPC_RMID, nullptr);
    return Status::Internal;
  }
  shm.shmaddr = shm_image->data;
  shm.readOnly = False;
  if (XShmAttach(display, &shm) == 0) {
    char* address = shm.shmaddr;
    shm_image->data = nullptr;
    XDestroyImage(shm_image);
    shm_image = nullptr;
    shmdt(address);
    shmctl(shm.shmid, IPC_RMID, nullptr);
    shm.shmid = -1;
    return Status::Internal;
  }
  XSync(display, False);
  // attach 后再标记删除：段在 detach（或进程死亡）时由内核回收，不会留下孤儿段。
  shmctl(shm.shmid, IPC_RMID, nullptr);
  return Status::Ok;
}

// 连接已经死了：不发任何 X 请求（连 XCloseDisplay 都不发），只把本地状态丢干净。
// SHM 段在 attach 成功时就 IPC_RMID 过了，进程退出/这里的 shmdt 都会让它自动回收。
void X11CaptureBackend::Impl::CloseLost() {
  display_lost = true;
  if (shm_image != nullptr) {
    shm_image->data = nullptr;
    XDestroyImage(shm_image);
    shm_image = nullptr;
  }
  if (shm_active && shm.shmaddr != nullptr) {
    shmdt(shm.shmaddr);
  }
  shm = XShmSegmentInfo{};
  shm_active = false;
  display = nullptr;
  root = 0;
  visual = nullptr;
  screen = 0;
  depth = 0;
}

void X11CaptureBackend::Impl::StopShm() {
  if (!shm_active) {
    return;
  }
  char* address = shm.shmaddr;
  if (display != nullptr && !display_lost) {
    XShmDetach(display, &shm);
    XSync(display, False);
  }
  if (shm_image != nullptr) {
    // data 是 shmat 出来的，不能交给 XDestroyImage（它会按 Xlib 自己的分配器释放）。
    shm_image->data = nullptr;
    XDestroyImage(shm_image);
    shm_image = nullptr;
  }
  if (address != nullptr) {
    shmdt(address);
  }
  shm = XShmSegmentInfo{};
  shm_active = false;
}

Status X11CaptureBackend::Impl::CopyImage(const XImage& image) {
  if (image.bits_per_pixel != 32 || image.depth < 24) {
    // 8/16bpp 的 ZPixmap 是调色板像素，不是 BGRA；本层不解码 colormap。
    return Status::NotSupported;
  }
  if (image.bytes_per_line <= 0 || static_cast<std::uint32_t>(image.bytes_per_line) < stride) {
    // 服务端给的行内字节数比我们算的还小，说明 bpp/depth 与预期不符，宁可报错也不越界读。
    return Status::NotSupported;
  }
  if (image.data == nullptr) {
    return Status::Internal;
  }

  for (std::uint32_t row = 0; row < target.height; ++row) {
    const char* source = image.data + static_cast<std::size_t>(row) * image.bytes_per_line;
    std::memcpy(buffer.data() + static_cast<std::size_t>(row) * stride, source, stride);
  }
  return Status::Ok;
}

X11CaptureBackend::X11CaptureBackend(bool allow_shm) : impl_(new Impl()) { impl_->allow_shm = allow_shm; }

X11CaptureBackend::~X11CaptureBackend() { Shutdown(); }

CaptureLevel X11CaptureBackend::level() const {
  // X11 直读/共享内存读屏在能力语义上就是「一块屏、不含光标、不做 GPU 合成」这一档，
  // 对应 CaptureLevel::X11Shm（W3.4 为 Linux 新增的档位）。
  //
  // 为什么不再报 GdiDesktop：GdiDesktop 在 Windows 上是「WGC/DXGI 都失败之后」的兜底，
  // 出现它本身就是降级信号。Linux 借用它会让指标把每台 Linux 机器都判成降级，
  // 并把人引向一条本平台并不存在的回退链（W3.3 报告 Needs 第 1 条）。
  // 名称仍是 x11_shm 而不是 x11：SHM 是这条路径的默认实现（StartShm 成功即用），
  // 取不到时退到 XGetImage 只影响性能，不改变「读的是哪一块屏」这个事实。
  return CaptureLevel::X11Shm;
}

bool X11CaptureBackend::cursor_baked() const {
  // 没接 XFixes：XGetImage/XShmGetImage 读的是根窗口内容，硬件光标不进去。
  // 上层据此**不隐藏**本地光标 —— 否则锁定态下用户一个光标都看不见（NYCD-15 M6 的教训）。
  return false;
}

bool X11CaptureBackend::shm_active() const noexcept { return impl_ != nullptr && impl_->shm_active; }

Status X11CaptureBackend::Init(const media::CaptureRequest& request) {
  // 重复 Init = 换采集目标（与 WGC/DXGI 一致），先彻底关掉旧连接再重来。
  Shutdown();

  Impl& state = *impl_;
  // 先装处理器再开连接：Xlib 的默认 IO 处理器是 exit(1)，没装过时任何一次「X 没了」
  // 都会把整个被控端带走（实测见 x11_io_guard.hpp 的注释）。
  InstallXioHandler();
  // 整个 Init 都在守卫内：X server 在「连上之后、枚举/建 SHM 之前」消失时，
  // XQueryExtension / RandR / XShmAttach 同样会触发 IO 错误（NYCD-352 F-08）。
  XioGuard guard;
  if (sigsetjmp(*guard.buffer(), 1) != 0) {
    state.CloseLost();
    return Status::IoError;
  }
  state.display = OpenDisplayWithEnvRetry();
  if (state.display == nullptr) {
    // DISPLAY 未设置、或 X server 在整个重试窗口内连续拒绝。
    // 两者都只能是 IoError：说不清是哪一种时也不能返回 Ok 让上层去抓一帧黑图。
    return Status::IoError;
  }
  state.display_lost = false;
  state.open_epoch = XioEpoch();
  state.screen = DefaultScreen(state.display);
  state.root = RootWindow(state.display, state.screen);
  state.visual = DefaultVisual(state.display, state.screen);
  state.depth = DefaultDepth(state.display, state.screen);

  // WSLg / Wayland 会话里的 :0 是 **rootless Xwayland**：每个窗口是各自的 Wayland surface，
  // 根窗口里没有画面。此时 `XShmGetImage(root)` 会「成功」地交回一张全零图（`XGetImage` 则
  // 直接 BadMatch），上层拿到的是一张全黑帧而不是一个错误 —— 2026-12-04 在 WSL2 + WSLg
  // 1.0.79 上实测（`reports/NYCD-130.md` §3）。这一行只说事实、不改行为：没有它，用户
  // 能看到的只有「连上了但画面不动」，而日志里 `capture_degraded` 还是 0。
  int wayland_opcode = 0;
  int wayland_event = 0;
  int wayland_error = 0;
  if (XQueryExtension(state.display, "XWAYLAND", &wayland_opcode, &wayland_event, &wayland_error) != 0) {
    std::fprintf(stderr,
                 "x11_capture: 检出 XWAYLAND 扩展（rootless Xwayland）：根窗口不含窗口内容，"
                 "抓帧会得到全黑画面。改用 Xvfb 显示或真实 X 桌面，见 docs/linux-host.md §9\n");
  }

  // 屏表另开一次连接（display_enum.cpp 内部持有），不复用 state.display：
  // 屏表只有一份实现，且屏可能在 Init 之后就变了 —— 让枚举走同一条路径比省一次 connect 重要。
  const std::vector<MonitorGeometry> monitors = EnumerateMonitors();
  const MonitorGeometry* target = FindMonitor(monitors, request.display_id);
  if (target == nullptr) {
    Shutdown();
    return Status::NotFound;
  }
  if (target->width == 0 || target->height == 0) {
    Shutdown();
    return Status::InvalidArgument;
  }
  // GetImage 请求里 x/y/width/height 是 INT16，超过 32767 会被服务端按位截断，
  // 结果是「抓到一块看起来正常但位置/尺寸错了的图」。拼接墙尺寸不在本层支持范围。
  if (target->width > 0x7FFF || target->height > 0x7FFF) {
    Shutdown();
    return Status::NotSupported;
  }

  state.target = *target;
  state.display_id = target->id;
  state.stride = state.target.width * 4u;
  state.buffer.assign(static_cast<std::size_t>(state.stride) * state.target.height, 0);

  if (state.allow_shm) {
    // SHM 起不来不影响能力：退回直读，只是多一次拷贝。
    state.shm_active = IsOk(state.StartShm());
  }
  return Status::Ok;
}

Status X11CaptureBackend::Acquire(media::FrameBuffer* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  Impl& state = *impl_;
  if (state.display_lost) {
    return Status::IoError;  // 连接死过：宿主按采集失败处理，下一次会话的 Init 重开
  }
  if (state.display == nullptr || state.buffer.empty()) {
    return Status::NotFound;  // 还没 Init 或已 Shutdown：明确报错，不出黑帧
  }
  if (XioEpoch() != state.open_epoch) {
    // 上一次抓帧之后 X 连接死过（X server 重启、合成器重启）。不在这里重连：宿主每条会话
    // 开始都会 Init，由那一步开新连接并重新枚举屏表 —— 比「抓帧线程偷偷换连接」可预期，
    // 也不会让帧尺寸在中途变一次。
    state.CloseLost();
    return Status::IoError;
  }

  // Xlib 的 IO 错误会 siglongjmp 回这里：连接死了而不是整个进程退出。
  XioGuard guard;
  if (sigsetjmp(*guard.buffer(), 1) != 0) {
    state.CloseLost();
    return Status::IoError;
  }

  if (state.shm_active) {
    if (XShmGetImage(state.display, state.root, state.shm_image, state.target.x, state.target.y, AllPlanes) == 0) {
      return Status::IoError;
    }
    const Status status = state.CopyImage(*state.shm_image);
    if (!IsOk(status)) {
      return status;
    }
  } else {
    XImage* image = XGetImage(state.display, state.root, state.target.x, state.target.y, state.target.width,
                              state.target.height, AllPlanes, ZPixmap);
    if (image == nullptr) {
      // 常见原因：这块屏在枚举之后被拔掉/分辨率变了（源矩形越界）、X server 正在关闭。
      return Status::IoError;
    }
    const Status status = state.CopyImage(*image);
    XDestroyImage(image);
    if (!IsOk(status)) {
      return status;
    }
  }

  const std::size_t size = static_cast<std::size_t>(state.stride) * state.target.height;
  out->data = state.buffer.data();
  out->capacity = size;
  out->size = size;
  out->width = static_cast<std::uint16_t>(std::min<std::uint32_t>(state.target.width, 0xFFFFu));
  out->height = static_cast<std::uint16_t>(std::min<std::uint32_t>(state.target.height, 0xFFFFu));
  out->stride = state.stride;
  out->format = PixelFmt::BGRA8;
  out->display_id = state.display_id;
  out->timestamp_us = MonotonicUs();
  out->cursor_baked = false;
  return Status::Ok;
}

void X11CaptureBackend::Release(media::FrameBuffer* frame) {
  // 像素内存归后端所有（buffer 复用），Release 只清「有效字节数」，与 GDI 后端同语义。
  if (frame != nullptr) {
    frame->size = 0;
  }
}

std::vector<DisplayInfo> X11CaptureBackend::EnumerateDisplays() const {
  // 走 platform 门面而不是复用本实例的连接：布局热插拔时本连接的 RandR 快照会过期，
  // 而且屏表只有一份实现（display_enum.cpp）。
  return platform::EnumerateDisplays();
}

void X11CaptureBackend::Shutdown() {
  if (impl_ == nullptr) {
    return;
  }
  Impl& state = *impl_;
  // 拆 SHM 与关连接同样会发 X 请求：连接已经死掉时不能让 Xlib 把进程带走。
  XioGuard guard;
  if (sigsetjmp(*guard.buffer(), 1) != 0) {
    state.CloseLost();
    state.buffer.clear();
    return;
  }
  // 先拆 SHM（XShmDetach 需要活着的连接），再关连接。
  state.StopShm();
  if (state.display != nullptr) {
    XCloseDisplay(state.display);
    state.display = nullptr;
  }
  state.root = 0;
  state.visual = nullptr;
  state.screen = 0;
  state.depth = 0;
  state.target = MonitorGeometry{};
  state.display_id = 0;
  state.stride = 0;
  // buffer 故意只清内容不释放容量：换屏又换回来时不必重新分配 8MB。
  state.buffer.clear();
}

}  // namespace linux_media
}  // namespace nycdesk
