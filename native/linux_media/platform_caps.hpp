// X11 捕获 / VA-API 编码 / XTest 注入的能力探测入口（W3 骨架）。
//
// DEFERRED：本仓库的验证环境是 Windows 开发机 + WSL2（无 X server、无 /dev/dri 渲染节点），
// 这三项**全部**无法在本机真实实现或验证，因此这里只保留与真实实现同签名的入口。
// 如实返回 Status::NotSupported —— 任何伪造的「探测成功」都会让上层误以为能力可用。
//
// 解锁条件：一台带 X11 交互桌面的 Linux 机器（Xlib/XShm/XTest 开发头 + libva）。
// 届时把这三个函数替换成真实探测（XOpenDisplay / XShmQueryExtension /
// XTestQueryExtension / vaInitialize），并按任务卡补 x11_capture.cpp /
// vaapi_encoder.cpp / xtest_backend.cpp。

#ifndef NYCDESK_LINUX_MEDIA_PLATFORM_CAPS_HPP_
#define NYCDESK_LINUX_MEDIA_PLATFORM_CAPS_HPP_

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace linux_media {

// 全部 DEFERRED：当前实现固定返回 Status::NotSupported。
Status ProbeX11Capture() noexcept;
Status ProbeVaapiEncoder() noexcept;
Status ProbeXTestInjection() noexcept;

}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_PLATFORM_CAPS_HPP_
