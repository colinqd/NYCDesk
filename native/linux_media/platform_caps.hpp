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
//
// W3.3 之后这里的状态变了、但返回值刻意没变：X11 屏表（display_enum.cpp）与抓帧
// （x11_capture.cpp）已经是真实实现并有像素级用例，只是**还没有 MediaEngine 把它们接起来**
// （media_engine_linux.cpp 仍缺）。所以 ProbeX11Capture 仍返回 NotSupported，含义是
// 「本平台还没有可用的媒体引擎」，而不是「X11 捕获不存在」——接引擎的那一步（W3.8）
// 才该让它按 XOpenDisplay 的真实结果回答，同时把 platform_caps_test 的断言一并改掉。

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
