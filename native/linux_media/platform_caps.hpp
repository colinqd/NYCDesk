// X11 捕获 / VA-API 编码 / XTest 注入的能力探测入口（W3 骨架）。
//
// DEFERRED（W3.8，外部门槛）：W3.1 起**编译环境**已经有了 —— 容器里装了 X11/libva dev 包，
// 这一级在 CI 里持续构建（见 container/ 与 .github/workflows/ci.yml）。缺的是**运行环境**：
// 没有带 X 交互会话与 /dev/dri 渲染节点的机器，所以捕获/编码/注入的行为无法验证。
// 因此这里只保留与真实实现同签名的入口，如实返回 Status::NotSupported ——
// 「能编过」不能当成「能跑对」，任何伪造的「探测成功」都会让上层误以为能力可用。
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
