// 摄像头消息在人读侧的唯一格式（schema_rev 21）。
//
// 为什么要有这一层：宿主与主控端各拼一份 "camera_state ..." 行，字段顺序/名字会在
// 下一次加字段时漂移，而这两行正是排障时唯一能对齐的两端证据（「客户端看到 denied、
// 宿主日志里是什么」）。漂移之后两份日志放在一起也看不出是同一条状态。
//
// 这里只做**格式化与打印**，不做任何判定：状态由 camera_session 决定，消息由
// peer_session 发送，本层不许改变任何一个字段的值。

#ifndef NYCDESK_SESSION_CAMERA_WIRE_HPP_
#define NYCDESK_SESSION_CAMERA_WIRE_HPP_

#include <cstdio>
#include <string_view>

#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

inline void PrintCameraStateLine(const protocol::CameraState& state) {
  const std::string_view name = protocol::CameraStreamStateName(state.state);
  std::printf(
      "camera_state state=%.*s camera_id=%s error=%s width=%u height=%u fps=%u kbps=%u "
      "occluded=%d\n",
      static_cast<int>(name.size()), name.data(), state.camera_id.c_str(),
      state.error_code.c_str(), static_cast<unsigned>(state.width),
      static_cast<unsigned>(state.height), static_cast<unsigned>(state.fps),
      static_cast<unsigned>(state.kbps), state.occluded ? 1 : 0);
  std::fflush(stdout);
}

inline void PrintCameraListLine(const protocol::CameraList& list) {
  std::printf("camera_list allowed=%d cameras=%u\n", list.allowed ? 1 : 0,
              static_cast<unsigned>(list.cameras.size()));
  std::fflush(stdout);
}

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_CAMERA_WIRE_HPP_
