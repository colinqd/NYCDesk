// 音频族消息在人读侧的唯一格式（麦克风 schema_rev 24、外放静音 schema_rev 29）。
//
// 与 camera_wire.hpp 同一条理由：宿主与主控端各拼一份 "audio_state ..." 行，字段顺序/名字
// 会在下一次加字段时漂移，而这两行正是排障时唯一能对齐的两端证据（「客户端看到 denied、
// 宿主日志里是什么」）。
//
// 这里只做**格式化与打印**，不做任何判定：状态由 audio_session 决定，消息由 peer_session
// 发送，本层不许改变任何一个字段的值。

#ifndef NYCDESK_SESSION_AUDIO_WIRE_HPP_
#define NYCDESK_SESSION_AUDIO_WIRE_HPP_

#include <cstdio>
#include <string_view>

#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

inline void PrintAudioStateLine(const protocol::AudioState& state) {
  const std::string_view name = protocol::AudioStreamStateName(state.state);
  std::printf(
      "audio_state state=%.*s audio_id=%s error=%s sample_rate=%u channels=%u kbps=%u "
      "frame_ms=%u asc=%u\n",
      static_cast<int>(name.size()), name.data(), state.audio_id.c_str(),
      state.error_code.c_str(), static_cast<unsigned>(state.sample_rate),
      static_cast<unsigned>(state.channels), static_cast<unsigned>(state.kbps),
      static_cast<unsigned>(state.frame_ms), static_cast<unsigned>(state.asc.size()));
  std::fflush(stdout);
}

// 外放静音（schema_rev 29）：宿主侧每一次动作一行。格式刻意是
// `host_audio mute=… reason=… seq=… err=…`：排查「点了没反应」时，mute 是想要/实际的状态，
// reason 是结论（Ok / Unsupported / Failed），err 是平台原始码（HRESULT）——
// 三者缺任一项都只能让人回代码里猜。
inline void PrintHostMuteLine(const protocol::HostAudioState& state, std::uint32_t os_error) {
  std::printf("host_audio mute=%d ok=%d reason=%s seq=%u err=%u error=%s\n",
              state.muted ? 1 : 0, state.ok ? 1 : 0,
              state.ok ? "ok" : (state.error_code == "HOST_AUDIO_UNSUPPORTED" ? "unsupported"
                                                                             : "failed"),
              static_cast<unsigned>(state.seq), static_cast<unsigned>(os_error),
              state.error_code.c_str());
  std::fflush(stdout);
}

inline void PrintAudioListLine(const protocol::AudioList& list) {
  // render=N：扬声器类端点几台（PR-2，NYCD-433）——老脚本按前缀解析，只加尾部字段。
  unsigned render = 0;
  for (const protocol::AudioDevice& device : list.devices) {
    if (device.endpoint == protocol::AudioEndpoint::Render) {
      ++render;
    }
  }
  std::printf("audio_list allowed=%d devices=%u render=%u\n", list.allowed ? 1 : 0,
              static_cast<unsigned>(list.devices.size()), render);
  std::fflush(stdout);
}

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_AUDIO_WIRE_HPP_
