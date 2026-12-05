// 音频帧的时长与时间戳换算（schema_rev 24）。
//
// 为什么单独一份、而且是**整数累加 + 取整差分**：
//   AAC-LC 一帧是 1024 样本，48 kHz 下是 21.333… ms。每帧写 21 ms，一分钟就快出 1 秒；
//   每帧写 22 ms，一分钟就慢出 1 秒。抖动缓冲按帧时长排程，快/慢都会让它自己把缓冲
//   撑爆或抽干 —— 而这两种病情在用户那里都表现为「声音偶尔卡一下」，最难归因。
// 正确做法：第 n 帧的结束时间 = round(n * frame_samples * 1000 / sample_rate)，时长是
// 相邻两个取整值的**差分**（21,21,22,…），于是累计误差恒为 0、单帧误差不超过 1 ms。
//
// 单独成文件的另一个原因：它是纯函数，MinGW 上就能把 1 秒/1 分钟/1 小时的累计误差钉住
// （真编码器只在 Windows 的 MSVC 工程里有）。

#ifndef NYCDESK_MEDIA_AUDIO_TIMING_HPP_
#define NYCDESK_MEDIA_AUDIO_TIMING_HPP_

#include <cstdint>

namespace nycdesk {
namespace media {

// 前 frames_before 帧累计的毫秒数（四舍五入）。frames_emitted 是**已经发出去的帧数**。
inline std::uint64_t AudioCumulativeMs(std::uint64_t frames_emitted, std::uint32_t frame_samples,
                                       std::uint32_t sample_rate) {
  if (sample_rate == 0) {
    return 0;
  }
  return (frames_emitted * frame_samples * 1000u + sample_rate / 2u) / sample_rate;
}

// 第 (frames_emitted) 帧的时长（毫秒，至少 1）：相邻两个累计值的差分。
// frames_emitted = 本帧之前已发出的帧数（第 0 帧传 0）。
inline std::uint16_t AudioFrameDurationMs(std::uint64_t frames_emitted, std::uint32_t frame_samples,
                                          std::uint32_t sample_rate) {
  const std::uint64_t before = AudioCumulativeMs(frames_emitted, frame_samples, sample_rate);
  const std::uint64_t after = AudioCumulativeMs(frames_emitted + 1u, frame_samples, sample_rate);
  const std::uint64_t delta = after >= before ? after - before : 0;
  // MediaHeader.duration_ms 是 u8：一帧不该超过 255 ms（0.25 s 的「音频帧」已经不是帧了）。
  if (delta == 0) {
    return 1;
  }
  return static_cast<std::uint16_t>(delta > 255u ? 255u : delta);
}

// 第 (frames_emitted) 帧第一个样本的时间戳（微秒）。
inline std::uint64_t AudioFramePtsUs(std::uint64_t frames_emitted, std::uint32_t frame_samples,
                                     std::uint32_t sample_rate) {
  if (sample_rate == 0) {
    return 0;
  }
  return frames_emitted * frame_samples * 1000000ull / sample_rate;
}

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_AUDIO_TIMING_HPP_
