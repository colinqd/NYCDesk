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

#include <cstdio>
#include <cstring>

#include "x11_internal.hpp"

namespace nycdesk {
namespace linux_media {
namespace {

char g_detail[160] = "not probed";

void NoteDetail(const char* text) noexcept {
  std::snprintf(g_detail, sizeof(g_detail), "%s", text == nullptr ? "" : text);
}

// 找出第一个能用 O_RDWR 打开的 DRM render 节点。只试 renderD128..renderD191：
// cardN 是显示节点的编号空间，用它做编码会在真机上拿到 EACCES/ENOSYS。
int OpenRenderNode(char* node, std::size_t capacity) noexcept {
  for (int index = 128; index < 192; ++index) {
    std::snprintf(node, capacity, "/dev/dri/renderD%d", index);
    const int fd = ::open(node, O_RDWR | O_CLOEXEC);
    if (fd >= 0) {
      return fd;
    }
  }
  return -1;
}

}  // namespace

Status ProbeX11Capture() noexcept {
  Display* display = XOpenDisplay(nullptr);
  if (display == nullptr) {
    // DISPLAY 未设置，或 X server 拒绝连接。两者都是「本机现在抓不了屏」。
    NoteDetail("XOpenDisplay failed");
    return Status::NotSupported;
  }
  XCloseDisplay(display);
  NoteDetail("x11 ok");
  return Status::Ok;
}

Status ProbeVaapiEncoder() noexcept {
  char node[32] = {0};
  const int fd = OpenRenderNode(node, sizeof(node));
  if (fd < 0) {
    NoteDetail("no /dev/dri/renderD* node");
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
  // 注入属 W3.8：XTest 扩展在这里能查到（容器里有 libXtst），但「扩展存在」不等于
  // 「能往活动会话里注入事件」——那需要真实输入焦点与安全策略。宁可报 NotSupported。
  return Status::NotSupported;
}

const char* ProbeDetail() noexcept { return g_detail; }

}  // namespace linux_media
}  // namespace nycdesk
