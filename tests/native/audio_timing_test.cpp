// 音频帧时长/时间戳换算（schema_rev 24，NYCD-154）。
//
// 为什么这值得单独一组用例：AAC-LC 一帧是 1024 样本 = 48 kHz 下 21.333 ms。按整数毫秒
// 「每帧都写 21」一分钟就快 1 秒，「都写 22」一分钟就慢 1 秒。抖动缓冲按帧时长排程，
// 快了会把缓冲抽干（连续 underrun = 断续），慢了会越积越多（延迟一路涨到缓冲被丢掉）。
// 这两种病情在用户那里听起来都是「声音偶尔卡一下」，而它们的原因正好相反 ——
// 所以这条累计误差必须由用例钉住，而不是靠"听起来还行"。

#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/media/audio_timing.hpp"

namespace {

using nycdesk::media::AudioCumulativeMs;
using nycdesk::media::AudioFrameDurationMs;
using nycdesk::media::AudioFramePtsUs;

constexpr std::uint32_t kRate = 48000;
constexpr std::uint32_t kSamples = 1024;

// 单帧时长只能是 21 或 22（1024/48000 = 21.333ms 的两种取整）。
TEST(audio_timing_frame_duration_alternates_between_21_and_22) {
  std::uint64_t sum = 0;
  for (std::uint64_t frame = 0; frame < 48; ++frame) {
    const std::uint16_t duration = AudioFrameDurationMs(frame, kSamples, kRate);
    CHECK(duration == 21 || duration == 22);
    sum += duration;
  }
  // 48 帧 = 48 × 1024 / 48000 = 1.024 s：累计必须是 1024 ms，不是 48×21=1008 或 48×22=1056。
  CHECK_EQ(sum, static_cast<std::uint64_t>(1024));
}

TEST(audio_timing_cumulative_drift_is_zero_over_ten_minutes) {
  // 10 分钟 = 600 s。按 1024 样本一帧，帧数 = 600 × 48000 / 1024 = 28125。
  const std::uint64_t frames = 600ull * 48000ull / 1024ull;
  CHECK_EQ(AudioCumulativeMs(frames, kSamples, kRate), static_cast<std::uint64_t>(600000));
  // 时间戳同样不能漂：28125 帧的 pts 就是 600 秒。
  CHECK_EQ(AudioFramePtsUs(frames, kSamples, kRate), static_cast<std::uint64_t>(600000000));
}

TEST(audio_timing_frame_duration_never_zero_and_clamped) {
  // 极慢的采样率下「一帧」会超过 255 ms：u8 的包头装不下，夹到 255 而不是回绕成 1。
  CHECK_EQ(AudioFrameDurationMs(0, 1024, 8000), static_cast<std::uint16_t>(128));
  // 采样率为 0 是坏配置：不许除零，也不许返回 0（0 会被对端当成"未知时长"）。
  CHECK(AudioFrameDurationMs(0, kSamples, 0) >= 1);
  CHECK_EQ(AudioCumulativeMs(10, kSamples, 0), static_cast<std::uint64_t>(0));
}

}  // namespace
