// Linux 媒体能力探测实现。
//
// 三条纪律：
//   1. 探测必须**真的做那件事**（开 X 连接 / 开渲染节点 / 查编码入口点），不许读版本宏
//      或编译开关来猜 —— 「头文件链上了」与「这台机器上能用」是两件事。
//   2. 失败一律返回 NotSupported 并把原因写进 ProbeDetail()，不返回 Internal 当万能错。
//   3. 探测不改任何全局状态：X 连接与 DRM fd 用完就关，vaInitialize 之后 vaTerminate。
//
// Xlib 只经 x11_internal.hpp 引入（宏污染隔离的唯一边界，理由见该文件）。

#include "platform_caps.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <va/va.h>
#include <va/va_drm.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

#include "x11_display_opener.hpp"
#include "x11_internal.hpp"
#include "x11_io_guard.hpp"

namespace nycdesk {
namespace linux_media {
namespace {

char g_detail[160] = "not probed";

void NoteDetail(const char* text) noexcept {
  std::snprintf(g_detail, sizeof(g_detail), "%s", text == nullptr ? "" : text);
}

// 第一处"节点存在但打不开"的原因。errno 只有在这一层还有意义，往上走就丢了。
char g_open_detail[160] = {0};

// 找出第一个能用 O_RDWR 打开的 DRM render 节点。只试 renderD128..renderD191：
// cardN 是显示节点的编号空间，用它做编码会在真机上拿到 EACCES/ENOSYS。
//
// 失败时把**真实原因**留在 [g_open_detail]：节点不存在（没 GPU / 驱动没装）与节点存在
// 但打不开（当前用户不在 render 组 → EACCES）要的是两个完全相反的动作。2026-12-02 在
// WSL 里实测撞到后者，`ls /dev/dri` 有 renderD128、探测却报"no /dev/dri/renderD* node"——
// 照那句话去装驱动就永远修不好，而真相是 `usermod -aG render`。
int OpenRenderNode(char* node, std::size_t capacity) noexcept {
  g_open_detail[0] = '\0';
  for (int index = 128; index < 192; ++index) {
    std::snprintf(node, capacity, "/dev/dri/renderD%d", index);
    const int fd = ::open(node, O_RDWR | O_CLOEXEC);
    if (fd >= 0) {
      return fd;
    }
    // ENOENT 是"这个编号上就是没有节点"，属正常；其余（EACCES/EPERM/ENODEV…）都算
    // "有节点但用不了"。只记第一处，够定位就行。
    if (errno != ENOENT && g_open_detail[0] == '\0') {
      std::snprintf(g_open_detail, sizeof(g_open_detail), "%s not openable: %s", node,
                    std::strerror(errno));
    }
  }
  return -1;
}

}  // namespace

Status ProbeX11Capture() noexcept {
  InstallXioHandler();
  XioGuard guard;
  if (sigsetjmp(*guard.buffer(), 1) != 0) {
    NoteDetail("X IO error during probe");
    return Status::NotSupported;
  }
  Display* display = OpenDisplayOnce();
  if (display == nullptr) {
    // DISPLAY 未设置，或 X server 拒绝连接。两者都是「本机现在抓不了屏」。
    NoteDetail("XOpenDisplay failed");
    return Status::NotSupported;
  }
  // 真发一次请求再关：只 XOpenDisplay 成功不代表连接还能用（X server 可能刚消失）。
  XSync(display, False);
  XCloseDisplay(display);
  NoteDetail("x11 ok");
  return Status::Ok;
}

Status ProbeVaapiEncoder() noexcept {
  char node[32] = {0};
  const int fd = OpenRenderNode(node, sizeof(node));
  if (fd < 0) {
    // 原因由 OpenRenderNode 写好了：「没有节点」与「有节点但打不开」必须分开报，
    // 否则排查方向会反（见该函数的注释）。
    NoteDetail(g_open_detail[0] != '\0' ? g_open_detail : "no /dev/dri/renderD* node");
    return Status::NotSupported;
  }

  VADisplay display = vaGetDisplayDRM(fd);
  if (display == nullptr) {
    NoteDetail("vaGetDisplayDRM failed");
    ::close(fd);
    return Status::NotSupported;
  }

  int major = 0;
  int minor = 0;
  const VAStatus initialized = vaInitialize(display, &major, &minor);
  if (initialized != VA_STATUS_SUCCESS) {
    char reason[96] = {0};
    std::snprintf(reason, sizeof(reason), "vaInitialize: %s", vaErrorStr(initialized));
    NoteDetail(reason);
    ::close(fd);
    return Status::NotSupported;
  }

  // H.264 的编码入口点按 profile 分档报，驱动不一定三档都支持，所以逐个查。
  static const VAProfile kProfiles[] = {VAProfileH264High, VAProfileH264Main,
                                        VAProfileH264ConstrainedBaseline};
  VAEntrypoint entries[64];
  bool has_encoder = false;
  const int capacity = vaMaxNumEntrypoints(display);
  const int limit = capacity < 64 ? capacity : 64;
  for (const VAProfile profile : kProfiles) {
    int count = 0;
    if (vaQueryConfigEntrypoints(display, profile, entries, &count) != VA_STATUS_SUCCESS) {
      continue;
    }
    const int bounded = count < limit ? count : limit;
    for (int index = 0; index < bounded; ++index) {
      if (entries[index] == VAEntrypointEncSlice || entries[index] == VAEntrypointEncSliceLP) {
        has_encoder = true;
        break;
      }
    }
    if (has_encoder) {
      break;
    }
  }

  vaTerminate(display);
  ::close(fd);

  if (!has_encoder) {
    // 有渲染节点、VA 也初始化成功，但没有 H.264 编码入口点：集成显卡只做解码、
    // 或驱动没装 media 栈时就是这个结果。这条原因必须写下来，否则会被误读成「没有 GPU」。
    NoteDetail("va initialized but no VAEntrypointEncSlice for H.264");
    return Status::NotSupported;
  }

  char ok[96] = {0};
  std::snprintf(ok, sizeof(ok), "vaapi ok (va %d.%d) h264_enc", major, minor);
  NoteDetail(ok);
  return Status::Ok;
}

Status ProbeXTestInjection() noexcept {
  // 真的开一条 X 连接去问扩展：容器里 libXtst 链上了不代表这台机器的 X server 有它
  // （远程 X、最小化 Xvfb、部分 Wayland 转发的 X 都没有）。
  InstallXioHandler();
  XioGuard guard;
  if (sigsetjmp(*guard.buffer(), 1) != 0) {
    NoteDetail("X IO error during probe");
    return Status::NotSupported;
  }
  Display* display = OpenDisplayOnce();
  if (display == nullptr) {
    NoteDetail("XOpenDisplay failed (no DISPLAY / server refused)");
    return Status::NotSupported;
  }
  int event_base = 0;
  int error_base = 0;
  int major = 0;
  int minor = 0;
  const int present = XTestQueryExtension(display, &event_base, &error_base, &major, &minor);
  XCloseDisplay(display);
  if (present == 0) {
    NoteDetail("XTest extension missing on this X server");
    return Status::NotSupported;
  }
  char ok[96] = {0};
  std::snprintf(ok, sizeof(ok), "xtest ok (%d.%d)", major, minor);
  NoteDetail(ok);
  return Status::Ok;
}

const char* ProbeDetail() noexcept { return g_detail; }

}  // namespace linux_media
}  // namespace nycdesk
