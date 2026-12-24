// 主控端播放侧的抖动缓冲（schema_rev 24 的第三路流 → schema_rev 29 的本端播放）。
//
// 口径**移植自** Android 主控端的 AudioJitterBuffer（apps/android/.../media/AudioJitterBuffer.kt，
// NYCD-154）：目标水位 80 ms、欠载下限 60 ms、上限 120 ms，序号跳空时"水位够就跳过、
// 不够就补静音"，水位超上限丢**最旧**的帧，迟到帧直接丢。三端（Kotlin / C++ / 未来的
// 别的壳）必须是同一套数字，否则同一条链路上两端听到的延迟与断续不一样。
//
// 与 Android 的差异只有一处，而且是结构性的：
//   * Android 自己按 `poll(nowMs)` 逐帧排程（nextDueMs），播放线程问"这一刻该播哪一帧"；
//   * Windows 上 WASAPI 的共享模式渲染循环**要求每次交出一块固定长度的 PCM**
//     （GetBuffer/ReleaseBuffer），节拍由音频引擎给。所以这里是 `Pull(frames)`：
//     每次按引擎要的长度取，取不够就补静音**在同一块里**。等价于 Android 的"到点取不到
//     就交静音"，只是粒度从一帧变成一块（通常 10 ms）。
// 两个实现共有的那条纪律一样：**绝不把后一帧提前播**。提前播就是音调抖动，比静音难听。
//
// 为什么放在 common 而不是 win_media：这套判据（水位、丢最旧、迟到、补静音）与操作系统
// 无关，Android 已有一份等价实现；平台层只该做 "解码 + 按块要 PCM + 写进 WASAPI"。
//
// 线程语义：**解码线程 Push、渲染线程 Pull**。内部有锁，临界区只有一次 deque 操作。

#ifndef NYCDESK_MEDIA_AUDIO_JITTER_HPP_
#define NYCDESK_MEDIA_AUDIO_JITTER_HPP_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace nycdesk {
namespace media {

// 水位三档（毫秒）。与 Android AudioJitterBuffer 的默认值逐字相同。
inline constexpr std::uint32_t kAudioJitterTargetMs = 80;
inline constexpr std::uint32_t kAudioJitterMinMs = 60;
inline constexpr std::uint32_t kAudioJitterMaxMs = 120;

// 可观测的账：UI 与诊断读它们，用例也靠它们断言"补了几帧静音/丢了几帧"。
// 没有这些计数，「声音偶尔卡一下」与「延迟一路涨」在日志里长得完全一样。
struct AudioJitterStats {
  std::uint32_t jitter_ms{0};        // 当前缓冲里有多少毫秒（含补进去的静音）
  std::uint64_t silence_samples{0};  // 补进静音的样本数（含启动前的等待）
  std::uint64_t gap_silence_frames{0};  // 序号跳空时补的静音**帧数**
  std::uint64_t gaps_skipped{0};     // 序号跳空但水位足够、直接跳过的帧数
  std::uint64_t late_dropped{0};     // 迟到/重复被丢的帧数
  std::uint64_t overflow_dropped{0}; // 超上限被丢的最旧帧数
};

class AudioJitterBuffer {
 public:
  explicit AudioJitterBuffer(std::uint32_t sample_rate = 48000,
                             std::uint32_t target_ms = kAudioJitterTargetMs,
                             std::uint32_t min_ms = kAudioJitterMinMs,
                             std::uint32_t max_ms = kAudioJitterMaxMs,
                             std::uint8_t channels = 1);

  // 收一帧解码后的 PCM（int16 交错，声道数由构造/Configure 给出）。
  // 返回 false = 这一帧是迟到/重复，已丢弃（不入队、不补静音）。
  bool Push(std::uint64_t seq, const std::int16_t* samples, std::size_t count,
            std::uint16_t duration_ms);

  // 取恰好 frames 个样本写进 out（不够的部分补 0，返回真实样本数）。
  // 调用方必须每次交出一整块：WASAPI 的 ReleaseBuffer 不接受"只写一半"。
  std::size_t Pull(std::int16_t* out, std::size_t frames);

  // 换格式（采样率/声道数）并清空：水位按「帧数」算毫秒，声道数不对会把
  // 立体声的 50 ms 当成 100 ms（提前开播、上限也提前丢帧）。
  void Configure(std::uint32_t sample_rate, std::uint8_t channels);

  // 会话结束 / 关开关：清空（水位与序号都归零，下次重开重新攒）。
  void Reset();

  // 是否已开始播放（攒够目标水位之后）。启动前的静音是正常的，不算欠载。
  bool playing() const;
  AudioJitterStats stats() const;

 private:
  std::size_t buffered_samples_locked() const;
  std::uint32_t buffered_ms_locked() const;
  void append_locked(const std::int16_t* samples, std::size_t count, std::uint16_t duration_ms);
  void drop_oldest_until_below_max_locked();

  std::uint32_t sample_rate_;
  std::uint8_t channels_;
  const std::uint32_t target_ms_;
  const std::uint32_t min_ms_;
  const std::uint32_t max_ms_;

  mutable std::mutex mutex_;
  struct Entry {
    std::vector<std::int16_t> samples;
    std::size_t offset{0};
    std::uint16_t duration_ms{0};
  };
  std::deque<Entry> queue_;
  bool started_{false};
  // expected_ = 下一帧应该是的序号（-1 = 还没收到过）。
  std::int64_t expected_{-1};
  AudioJitterStats stats_{};
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_AUDIO_JITTER_HPP_
