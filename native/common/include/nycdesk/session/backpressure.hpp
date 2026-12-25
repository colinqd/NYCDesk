// 背压与丢帧的**纯计算**：视频/摄像头两路积压预算 + 可复现的概率丢帧。
//
// 为什么单独一个 TU：这三样是宿主会话循环里唯一"只依赖几个整数、与媒体/传输/OS 无关"的判据，
// 以前夹在 6000 行的 host_runner.cpp 中间，改一个阈值要在整个编译单元里翻。搬出来之后
// 它们可以被任何一端复用（主控端的判定用的是同一个 250 ms，见 media/backlog_budget.hpp）。
//
// 一个数只写一次：视频那条的窗口来自 `media/backlog_budget.hpp`，这里不再另起同名常量 ——
// 两处各写一份 250 时，改一侧两侧单测都还是绿的。

#ifndef NYCDESK_SESSION_BACKPRESSURE_HPP_
#define NYCDESK_SESSION_BACKPRESSURE_HPP_

#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace session {

/** 视频道当前允许的积压字节数；link_kbps == 0（还没收到过反馈）时给宽松定值。 */
std::size_t VideoBacklogLimit(std::uint32_t link_kbps) noexcept;

/** 在途视频折成链路时间的毫秒数；link_kbps == 0 时返回 0 = "没法判"。 */
std::uint32_t VideoBacklogMs(std::size_t queued_bytes, std::uint32_t link_kbps) noexcept;

/**
 * 在途关键帧的字节数（NYCD-414）。
 *
 * 为什么需要它：积压判据把「在途字节 ÷ 实测速率」折成毫秒，而实测速率是**内容码率** ——
 * 静态桌面 30fps 下内容码率只有 ~2 Mbps，一颗 228 KB 的 IDR 会被折成 800+ ms 积压，
 * 超过 250 ms 预算，把自适应一路按到地板。可关键帧是必须整颗送达的突发，不是「我们产出的
 * 比链路送得出去的多」；折算积压时该把它扣掉，剩下的 P 帧积压才是真拥塞证据。
 *
 * 口径：记下关键帧入队时的累计已发字节数（SendQueue 的 video.bytes_sent），之后用
 * 「已发字节增量」扣减它 —— 视频道是 FIFO，关键帧没发完之前发出去的字节都属于它。
 * 同一时刻只跟踪最近一颗：两颗关键帧同时在途本身就是真积压，旧的那颗不再扣（保守）。
 */
class InflightKeyframeTracker {
 public:
  void Record(std::uint32_t bytes, std::uint64_t bytes_sent_mark) noexcept {
    bytes_ = bytes;
    sent_mark_ = bytes_sent_mark;
    active_ = bytes > 0;
  }
  std::size_t InflightBytes(std::uint64_t bytes_sent_now) const noexcept {
    if (!active_) {
      return 0;
    }
    const std::uint64_t sent_since =
        bytes_sent_now >= sent_mark_ ? bytes_sent_now - sent_mark_ : 0;
    return bytes_ > sent_since ? static_cast<std::size_t>(bytes_ - sent_since) : 0;
  }
  void Reset() noexcept {
    bytes_ = 0;
    sent_mark_ = 0;
    active_ = false;
  }

 private:
  std::uint32_t bytes_{0};
  std::uint64_t sent_mark_{0};
  bool active_{false};
};

/** 扣掉在途关键帧之后的积压字节数（下溢夹到 0）。 */
inline std::size_t VideoBacklogBytes(std::size_t queued_bytes,
                                     std::size_t inflight_keyframe_bytes) noexcept {
  return queued_bytes > inflight_keyframe_bytes ? queued_bytes - inflight_keyframe_bytes : 0;
}

/** 摄像头那一路当前允许的积压字节数（只看摄像头自己的速率，与桌面无关）。 */
std::size_t CameraBacklogLimit(std::uint32_t camera_kbps) noexcept;

/** 概率丢帧：判定只依赖 (frame_id, seed)，同一个 seed 永远丢同一批帧。 */
bool DropByRate(std::uint32_t frame_id, std::uint32_t seed, std::uint32_t percent) noexcept;

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_BACKPRESSURE_HPP_
