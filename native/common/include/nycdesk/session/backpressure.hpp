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
#include <deque>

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

/**
 * 在途**队头**帧的字节数（NYCD-506）：关键帧与 P 帧都按 FIFO 精确跟踪。
 *
 * 为什么不能只看「最新一帧」或只扣关键帧：GDI 回退下，桌面瞬变会让编码器吐出一颗 200-300 KB
 * 的 P 帧（软件 MFT 在不可压内容上不执行码控）。它排在队头慢慢发时，后面新入队的小 P 帧会
 * 让 last_frame_bytes 变小，旧公式改扣小帧、把队头大帧算成 200+ ms 积压 → 反馈门判拥塞 →
 * 自适应把码率按到 1700 → 预算 cap 1955 kbps 装不下后续大帧 → 连续拒发 → fps 0.6-10。
 *
 * 口径：每次成功入队记录这颗帧在线性字节流里的总大小（含分片头，必须与 SendQueue 的
 * video.bytes_sent 同单位）；用累计 bytes_sent 的增量依次扣掉队头，返回队头还剩多少。
 * 队头之后压着的帧才是积压；队头本身是「必须整颗送达的突发」，由调用方用
 * VideoBacklogBytes(queued, InflightBytes(...)) 扣掉。
 */
class InflightFrameTracker {
 public:
  void Enqueue(std::size_t wire_bytes) noexcept {
    if (wire_bytes > 0) {
      frames_.push_back(wire_bytes);
    }
  }
  std::size_t InflightBytes(std::uint64_t bytes_sent_now) noexcept {
    if (!primed_) {
      primed_ = true;
      last_sent_ = bytes_sent_now;
    }
    std::uint64_t delta = bytes_sent_now >= last_sent_ ? bytes_sent_now - last_sent_ : 0;
    last_sent_ = bytes_sent_now;
    while (delta > 0 && !frames_.empty()) {
      const std::size_t head = frames_.front();
      if (delta >= head) {
        delta -= head;
        frames_.pop_front();
      } else {
        frames_.front() = head - static_cast<std::size_t>(delta);
        delta = 0;
      }
    }
    return frames_.empty() ? 0 : frames_.front();
  }
  void Reset() noexcept {
    frames_.clear();
    last_sent_ = 0;
    primed_ = false;
  }

 private:
  std::deque<std::size_t> frames_;
  std::uint64_t last_sent_{0};
  bool primed_{false};
};

/** 扣掉在途关键帧之后的积压字节数（下溢夹到 0）。 */
inline std::size_t VideoBacklogBytes(std::size_t queued_bytes,
                                     std::size_t inflight_keyframe_bytes) noexcept {
  return queued_bytes > inflight_keyframe_bytes ? queued_bytes - inflight_keyframe_bytes : 0;
}

/**
 * 积压折算用的速率：无发送侧背压时以目标码率为下限；有背压时用实测链路速率（NYCD-506）。
 *
 * 为什么不能只用实收速率：它是**内容码率**。桌面静止/内容便宜时内容码率会塌到几百 kbps
 * （现场 323 kbps），250ms 预算因此只剩 10 KB —— 小于一颗关键帧/一帧 P 帧，于是积压判据
 * 把「一帧在飞」当成拥塞证据，自适应一路降档并逼出新的 IDR，形成「降档 → IDR → 积压 →
 * 再降档」的螺旋；同时 stale 丢帧把内容码率压得更低。内容便宜、发送侧没有背压时，目标
 * 码率才是我们打算发出去的速率：目标 4000 时 250ms 是 125 KB，目标 1700 时是 53 KB。
 *
 * 但发送侧已经背压（Channel 缓冲顶满 / SendQueue deferred_for_backpressure 增长）时，
 * 内容便宜不再是原因：链路容量就是实测值。继续拿目标 4000 当下限会把 24 KB/s（192 kbps）
 * 链路上的 250ms 预算从 6 KB 放大到 125 KB（5.2 秒），VideoBacklogMs 少报 9-21 倍
 * （NYCD-511 M2）。此时优先用主控端实收速率，没有反馈时退回 SendQueue 自己的实测速率；
 * 两者都没有才回落到目标下限（未知速率宁可不丢帧）。
 */
inline std::uint32_t BacklogRateKbps(std::uint32_t feedback_link_kbps,
                                     std::uint32_t target_kbps,
                                     bool send_backpressured,
                                     std::uint32_t send_link_kbps) noexcept {
  if (send_backpressured) {
    const std::uint32_t measured =
        feedback_link_kbps != 0 ? feedback_link_kbps : send_link_kbps;
    if (measured != 0) {
      return measured;
    }
  }
  return feedback_link_kbps > target_kbps ? feedback_link_kbps : target_kbps;
}

/** 摄像头那一路当前允许的积压字节数（只看摄像头自己的速率，与桌面无关）。 */
std::size_t CameraBacklogLimit(std::uint32_t camera_kbps) noexcept;

/** 概率丢帧：判定只依赖 (frame_id, seed)，同一个 seed 永远丢同一批帧。 */
bool DropByRate(std::uint32_t frame_id, std::uint32_t seed, std::uint32_t percent) noexcept;

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_BACKPRESSURE_HPP_
