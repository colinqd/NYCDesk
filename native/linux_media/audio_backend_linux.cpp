// 麦克风采集与 AAC 编码（Linux）：本版不提供平台实现，如实返回 NotSupported。
//
// 为什么不能返回 Ok + nullptr：那是 Windows 的「音频子系统可用，但本机没有一个麦克风」，
// 主控端看到的是「这台机器没有麦克风」。Linux 上是**这一层还没实现**（PulseAudio/PipeWire
// 未接），对用户的下一步完全不同 —— 前者换台机器，后者是等这一侧补齐。
// 宿主据此打印 `audio_backend ok=0 reason=NotSupported`，会话层把 state=Error 连同
// 「this platform build has no audio capture backend」回给主控端，不静默、也不冒充没设备。
//
// 为什么 AAC 编码这一侧同样是 NotSupported：没有采集就没有编码的必要，但**必须**给一个
// 定义 —— native/host/main.cpp 无条件引用两个创建入口，少一个就是链接期 undefined reference。
// 将来接 PipeWire 时，替换本文件即可：接口在 common/media/audio.hpp 与 audio_encoder.hpp，
// 两个平台的实现必须给同一份语义（枚举、设备消失信号、PCM 格式、Release 配对）。

#include <cstdio>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/audio.hpp"
#include "nycdesk/media/audio_encoder.hpp"

namespace nycdesk {
namespace media {

Status CreateAudioCaptureBackend(AudioCaptureBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  std::fprintf(stderr,
               "audio_backend platform=linux supported=0 reason=pipewire_not_implemented\n");
  return Status::NotSupported;
}

Status CreateAudioEncoder(const AudioEncoderConfig& /*config*/, AudioEncoder** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  std::fprintf(stderr, "audio_encoder platform=linux supported=0 reason=not_implemented\n");
  return Status::NotSupported;
}

}  // namespace media
}  // namespace nycdesk
