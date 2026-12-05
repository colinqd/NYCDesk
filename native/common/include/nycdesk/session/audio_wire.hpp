// 麦克风消息在人读侧的唯一格式（schema_rev 24）。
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

inline void PrintAudioListLine(const protocol::AudioList& list) {
  std::printf("audio_list allowed=%d devices=%u\n", list.allowed ? 1 : 0,
              static_cast<unsigned>(list.devices.size()));
  std::fflush(stdout);
}

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_AUDIO_WIRE_HPP_
