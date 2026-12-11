// 主控端播放与被控端外放静音（Linux）：本版两份都没有平台实现，如实返回 NotSupported
// （schema_rev 29，COL-255）。
//
// 为什么合在一个文件里：两份实现的主体都是"接口在 common、本平台未接、如实回 NotSupported"，
// 而它们**必须给同一份语义**（Ok + nullptr 是"有音频子系统但没有设备"，NotSupported 才是
// "这一层还没有"）。分开写两份的结果是两次独立决策、两种措辞，而用户看到的都是"没声音"。
//
// 为什么不能返回 Ok + nullptr：那会让主控端显示「本机没有音频设备」（用户去插耳机），
// 而真正该看到的是一句"本版本不支持在本机播放"。
//
// 将来接 PipeWire/PulseAudio 时替换本文件，并保持与 native/win_media/audio_player_win.cpp
// 同一套口径（AAC-LC 解码 + 抖动缓冲的目标延迟/丢帧策略）。

#include <cstdio>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/audio_player.hpp"
#include "nycdesk/session/host_mute.hpp"

namespace nycdesk {
namespace media {

Status CreateAudioPlaybackBackend(AudioPlaybackBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  std::fprintf(stderr, "audio_playout platform=linux supported=0 reason=not_implemented\n");
  return Status::NotSupported;
}

}  // namespace media

namespace session {

Status CreateHostMuteBackend(HostMuteBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  std::fprintf(stderr, "host_mute platform=linux supported=0 reason=pipewire_not_implemented\n");
  return Status::NotSupported;
}

}  // namespace session
}  // namespace nycdesk
