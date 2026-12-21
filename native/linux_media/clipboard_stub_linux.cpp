// 剪贴板（Linux）：本版没有平台实现，如实返回 NotSupported（schema_rev 34，NYCD-328）。
//
// 为什么单独一个文件而不是塞进 av_playback_stubs_linux.cpp：那个文件的名字与注释都在讲
// "音频"，而剪贴板与音频没有任何共同点（X11 的 XGetSelectionOwner/XConvertSelection 与
// Wayland 的 wl_data_device 是两套完全不同的异步协议，连"读一次剪贴板"都要一个事件循环）。
// 混进去之后，将来接 X11 的人会在一份叫"音频桩"的文件里改剪贴板。
//
// 为什么不能返回 Ok + nullptr：那会被读成"有剪贴板但此刻是空的"，界面于是显示"远端
// 剪贴板为空"；而真正该看到的是一句"本版本不支持剪贴板"。Ok + nullptr 与 NotSupported
// 的差别就是"空"与"没有"的差别 —— 与 host_mute 同一条纪律。
//
// 将来接 X11 时替换本文件：XConvertSelection 是**异步**的（要等 SelectionNotify），
// 所以实现里必须自带一个事件循环或把结果回调出去，不能照 Windows 的同步 Read 形状硬套。

#include <cstdio>

#include "nycdesk/common/status.hpp"
#include "nycdesk/session/clipboard_channel.hpp"

namespace nycdesk {
namespace session {

Status CreateClipboardBackend(ClipboardBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  std::fprintf(stderr, "clipboard platform=linux supported=0 reason=x11_not_implemented\n");
  return Status::NotSupported;
}

}  // namespace session
}  // namespace nycdesk
