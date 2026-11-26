// input_stats 的推送节奏：状态走节流，事件立刻推。
//
// 为什么需要它：Android 拖动是 60–120 事件/秒，而统计消息与视频帧走同一条 TCP。
// 每条输入推一次统计，等于在控制通道上再叠一份 60–120 条/秒的 JSON——把延迟预算
// 花在诊断数据上。schema 给出的节奏就是「1s 或每 N 条」（protocol.toml 的
// [session.input_stats] 注释），这里按那个口径落地。
//
// 为什么不能统一压进节流窗口：这条通道存在的理由就是「注入被系统拦了要立刻看见」。
// 计数其实分两类：
//   * applied / dropped_stale / merged 是**状态**：晚 1s 报不影响任何判断；
//   * rejected / delivery_errors / text_rejected 是**事件**：那一次点击已经被丢了，
//     用户正盯着屏幕等反应。压进窗口等于在「点了没反应」的那一秒里什么都不说，
//     正好抹掉这条消息的存在理由。
// 所以事件绕过窗口，其余按「满 1s 或满 N 条先到先发」。
//
// 调用约定：
//   * 每处理一条输入或文本调一次 ShouldPushNow（它自己数「距上次推了几条」）；
//   * 真正发出成功后再调 MarkPushed —— 发送失败不算推过，下一拍会重试；
//   * 会话收尾用 NeedsFinalPush 补终值，只有「与上次发出去的值不同」才补：
//     否则 100 条输入的最后一拍会多推一条纯重复，而接收方本来就能容忍重复，
//     多推只浪费带宽。

#ifndef NYCDESK_INPUT_INPUT_STATS_THROTTLE_HPP_
#define NYCDESK_INPUT_INPUT_STATS_THROTTLE_HPP_

#include <cstdint>

#include "nycdesk/input/input_pipeline.hpp"

namespace nycdesk {
namespace input {
namespace detail {

// 「事件类」计数：任一变化都意味着发生了一次用户可感知的失败。
inline std::uint64_t EventCounters(const InputStats& stats) noexcept {
  return stats.rejected + stats.delivery_errors + stats.text_rejected;
}

// 上线可见的 7 个计数是否完全相同（merged_moves 不在 wire 上，不参与比较）。
inline bool SameWireCounters(const InputStats& left, const InputStats& right) noexcept {
  return left.applied == right.applied && left.dropped_stale == right.dropped_stale &&
         left.rejected == right.rejected && left.delivery_errors == right.delivery_errors &&
         left.text_applied == right.text_applied && left.text_rejected == right.text_rejected &&
         left.release_all_count == right.release_all_count;
}

}  // namespace detail

struct InputStatsThrottle {
  // 与 schema 注释的「1s 或每 N 条」一致。N 取 20：100 条/秒的拖动下仍然 ≤5 次/秒的
  // 量级，同时保证「手点几十下」的场景不至于一秒只有一条。
  std::uint64_t interval_ms{1000};
  std::uint64_t every_messages{20};

  // counters 是 pipeline 的累计值；now_ms 由调用方注入（测试用假时钟）。
  bool ShouldPushNow(const InputStats& counters, std::uint64_t now_ms) {
    // 首拍只记起点、不推：全零的基线不带任何信息，接收方本来就把「没收到」当 0。
    // 这样「满 1s」这条判据在假时钟（从 0 起）与真时钟（epoch 毫秒）下行为一致，
    // 不会出现「测试里第一拍就推、线上却要等」这种两边都说不清的分歧。
    if (!started_) {
      started_ = true;
      last_push_ms_ = now_ms;
    }
    ++calls_since_push_;
    if (detail::EventCounters(counters) != detail::EventCounters(last_pushed_)) {
      return true;
    }
    if (calls_since_push_ >= every_messages) {
      return true;
    }
    return now_ms - last_push_ms_ >= interval_ms;
  }

  void MarkPushed(const InputStats& counters, std::uint64_t now_ms) {
    last_pushed_ = counters;
    pushed_once_ = true;
    last_push_ms_ = now_ms;
    calls_since_push_ = 0;
  }

  bool NeedsFinalPush(const InputStats& counters) const {
    return !pushed_once_ || !detail::SameWireCounters(counters, last_pushed_);
  }

 private:
  InputStats last_pushed_{};
  // 是否已经有过一次推送（收尾判断用）；与 started_ 分开：首拍只记起点、不推。
  bool pushed_once_{false};
  bool started_{false};
  std::uint64_t last_push_ms_{0};
  std::uint64_t calls_since_push_{0};
};

}  // namespace input
}  // namespace nycdesk

#endif  // NYCDESK_INPUT_INPUT_STATS_THROTTLE_HPP_
