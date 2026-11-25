// Linux 媒体能力探测骨架实现（X11 / VA-API / XTest）。
//
// DEFERRED：本机没有可用的 Linux 桌面会话，X11 捕获、VA-API 编码、XTest 注入都
// 无法编译验证，更不能谎报可用。详细阻塞原因与解锁条件见 platform_caps.hpp。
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
