// 被控端外放静音（Linux）：本版不提供平台实现，如实返回 NotSupported（schema_rev 29）。
//
// 为什么不返回 Ok + nullptr：那是 Windows 的「音频子系统可用，但本机没有默认播放设备」，
// 主控端据此显示「这台机器没有扬声器」。Linux 上是**这一层还没实现**（PulseAudio/PipeWire
// 未接），用户该做的是在被控端机器上手动静音 —— 宿主据此回 HOST_AUDIO_UNSUPPORTED，
// 主控端显示「被控端不支持」并保持按钮可点（**不能**让用户以为点坏了）。
//
// 与 audio_backend_linux.cpp 同一处理口径：接口在 common/session/host_mute.hpp，
// 将来接 PipeWire（wpctl / pactl 的等价 C API）时替换本文件即可，会话层与协议不用改。

#include <cstdio>

#include "nycdesk/common/status.hpp"
#include "nycdesk/session/host_mute.hpp"

namespace nycdesk {
namespace session {

Status CreateHostMuteBackend(HostMuteBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  std::fprintf(stderr, "host_mute platform=linux supported=0 reason=pipewire_not_implemented
");
  return Status::NotSupported;
}

}  // namespace session
}  // namespace nycdesk
