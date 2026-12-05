#include "nycdesk/media/peer_picture.hpp"

namespace nycdesk {
namespace media {

PeerPictureGate::Decision PeerPictureGate::Observe(const Input& in) noexcept {
  Decision decision;
  if (!in.feedback_seen || in.recv_frames != 0) {
    // 老客户端不发声，或者对端已经收到过东西：这两种情况都不动手，连计数器一起清掉
    // （「曾经收不到、现在收到了」之后不该带着旧计数继续判）。
    zero_samples_ = 0;
    return decision;
  }
  if (in.tx_frames == 0) {
    // 我们一帧都还没交出去：`must_send` 里 `video_tx_frames == 0` 已经保证会发首帧，
    // 这里再动手只会把首帧重复发一遍。
    return decision;
  }
  ++zero_samples_;
  decision.zero_samples = zero_samples_;
  if (zero_samples_ < kSamplesToForce) {
    return decision;
  }
  // 第一次强制不等间隔：会话里第一次发现「对端一帧都没有」时就该立刻动，
  // 那一刻距离上次发送可能只有几百毫秒，而它已经是故障状态。
  if (has_forced_ && in.now_us > last_force_us_ && in.now_us - last_force_us_ < kMinForceIntervalUs) {
    return decision;
  }
  decision.force_send = true;
  decision.force_keyframe = true;
  last_force_us_ = in.now_us;
  has_forced_ = true;
  return decision;
}

}  // namespace media
}  // namespace nycdesk
