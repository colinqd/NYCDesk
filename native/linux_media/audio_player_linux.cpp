// 主控端播放（Linux）：本版不提供平台实现，如实返回 NotSupported（schema_rev 29）。
//
// 为什么不能返回 Ok + nullptr：那是"有音频子系统但本机没有播放设备"，主控端会显示
// 「本机没有音频设备」；而这里真正的意思是「这一层还没有」，用户该看到的是一句"本版本
// 不支持在本机播放"而不是去插耳机。
//
// 将来接 PipeWire/PulseAudio 时替换本文件即可：接口在 common/media/audio_player.hpp，
// 解码（AAC-LC）与抖动缓冲的口径必须与 Windows 实现一致（后者在 win_media/audio_player_win.cpp）。

#include <cstdio>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/audio_player.hpp"

namespace nycdesk {
namespace media {

Status CreateAudioPlaybackBackend(AudioPlaybackBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  std::fprintf(stderr, "audio_playout platform=linux supported=0 reason=not_implemented
");
  return Status::NotSupported;
}

}  // namespace media
}  // namespace nycdesk
