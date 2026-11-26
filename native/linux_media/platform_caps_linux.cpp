// Linux 媒体能力探测骨架实现（X11 / VA-API / XTest）。
//
// DEFERRED：这三项现在能编译（容器提供了 X11/libva 头），但没有真实 X 会话与渲染节点，
// 行为无法验证，更不能谎报可用。详细阻塞原因与解锁条件见 platform_caps.hpp。
//
// 这三个函数是**能力探测**，不是实现：调用方据此决定是否走 Linux 专有路径。
// 在真实实现落地前，它们必须稳定返回 NotSupported，让上层回落到软编/其他通道。

#include "platform_caps.hpp"

namespace nycdesk {
namespace linux_media {

Status ProbeX11Capture() noexcept { return Status::NotSupported; }

Status ProbeVaapiEncoder() noexcept { return Status::NotSupported; }

Status ProbeXTestInjection() noexcept { return Status::NotSupported; }

}  // namespace linux_media
}  // namespace nycdesk
