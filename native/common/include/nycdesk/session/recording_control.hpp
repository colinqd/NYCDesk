// 主控端录像的两路录制器（桌面 stream 0 / 摄像头 stream 1）的持有者。
//
// 为什么与 CameraControl 不同、不再走「UI 登记 → 会话线程发请求」的队列：
// 录制器本身是线程安全的状态机（Start/Stop/Snapshot 可跨线程调用，写盘在它自己的
// 写线程），没有需要在会话线程上才能做的网络动作。会话线程只负责三件事：
//   * 把 TakeFrame 拿到的压缩帧（解码前）投给对应录制器；
//   * 等关键帧期间按节拍发 keyframe_request(Recovery, stream_id)；
//   * 摄像头流停止 / 会话结束时兜底收尾。
// 这样「UI 点开始」与「会话线程投帧」之间没有中间队列，也不存在请求丢失或重复起录。
//
// FFI 与会话线程共享同一对 shared_ptr：快照、message、path 都从录制器自身读（单一真相），
// 本类只做 kind 取用与协议 stream_id 映射。

#ifndef NYCDESK_SESSION_RECORDING_CONTROL_HPP_
#define NYCDESK_SESSION_RECORDING_CONTROL_HPP_

#include <array>
#include <cstdint>
#include <memory>

#include "nycdesk/media/h264_recorder.hpp"
#include "nycdesk/session/peer_session.hpp"

namespace nycdesk {
namespace session {

// 摄像头画面是否已经离开 Streaming（用于收尾摄像头录制）。
// 宿主在遮挡变化/发送背压自适应时会**重复**发 state=Streaming 的 camera_state（PublishCameraState
// 无去重），不能把「仍在 Streaming 的重复通知」当成离开；Starting 是「正在开」也不是停止。
// 只有从 Streaming 切到其它状态，或进入 Stopped/Denied/Error 才算画面断了。
inline bool CameraStreamStopsRecording(bool was_streaming,
                                       protocol::CameraStreamState next) noexcept {
  return (was_streaming && next != protocol::CameraStreamState::Streaming) ||
         next == protocol::CameraStreamState::Stopped ||
         next == protocol::CameraStreamState::Denied ||
         next == protocol::CameraStreamState::Error;
}

class RecordingControl {
 public:
  static constexpr int32_t kKindScreen = 0;
  static constexpr int32_t kKindCamera = 1;

  RecordingControl()
      : recorders_{std::make_shared<media::H264Recorder>(media::RecordingKind::kScreen),
                   std::make_shared<media::H264Recorder>(media::RecordingKind::kCamera)} {}

  std::shared_ptr<media::H264Recorder> recorder(int32_t kind) const {
    if (kind == kKindScreen) {
      return recorders_[0];
    }
    if (kind == kKindCamera) {
      return recorders_[1];
    }
    return nullptr;
  }

  std::shared_ptr<media::H264Recorder> screen() const { return recorders_[0]; }
  std::shared_ptr<media::H264Recorder> camera() const { return recorders_[1]; }

  // 协议 stream_id（桌面 0 / 摄像头 1）→ 对应录制器；其它流返回空。
  std::shared_ptr<media::H264Recorder> ForStream(std::uint8_t stream_id) const {
    if (stream_id == kDesktopStreamId) {
      return recorders_[0];
    }
    if (stream_id == kCameraStreamId) {
      return recorders_[1];
    }
    return nullptr;
  }

 private:
  std::array<std::shared_ptr<media::H264Recorder>, 2> recorders_;
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_RECORDING_CONTROL_HPP_
