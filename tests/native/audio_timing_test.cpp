// 音频帧时长/时间戳换算（schema_rev 24，NYCD-154）。
//
// 为什么这值得单独一组用例：AAC-LC 一帧是 1024 样本 = 48 kHz 下 21.333 ms。按整数毫秒
// 「每帧都写 21」一分钟就快 1 秒，「都写 22」一分钟就慢 1 秒。抖动缓冲按帧时长排程，
// 快了会把缓冲抽干（连续 underrun = 断续），慢了会越积越多（延迟一路涨到缓冲被丢掉）。
// 这两种病情在用户那里听起来都是「声音偶尔卡一下」，而它们的原因正好相反 ——
// 所以这条累计误差必须由用例钉住，而不是靠"听起来还行"。

#include <cmath>
#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/media/audio_level.hpp"
#include "nycdesk/media/audio_timing.hpp"

namespace {

using nycdesk::media::AmplitudeToDbfs;
using nycdesk::media::ApplyGain;
using nycdesk::media::AudioAgc;
using nycdesk::media::AudioCumulativeMs;
using nycdesk::media::AudioFrameDurationMs;
using nycdesk::media::AudioFramePtsUs;
using nycdesk::media::kSilentDbfs;
using nycdesk::media::MeasurePcm;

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

// 电平与增益（NYCD-198「声音特别小」）：判据是用户的一句话拆成的两个数。
//
// 这一组钉住三件容易写错、写错之后数字看起来仍然"合理"的事：
//   1. 静音不许报 0 dBFS（0 = 满刻度，报 0 等于把静音说成最响）；
//   2. 满刻度的正弦 RMS 是 -3 dBFS（峰值才是 0）—— 拿峰值当 RMS 会把所有读数报高 3 dB 以上；
//   3. 加增益过头时**不许静默削顶**：实际应用值必须低于请求值，并且限幅次数要能数到。
TEST(audio_timing_level_reports_silence_at_floor_not_zero) {
  std::int16_t silence[64] = {0};
  const auto level = MeasurePcm(silence, 64);
  CHECK_EQ(level.rms_dbfs, kSilentDbfs);
  CHECK_EQ(level.peak_dbfs, kSilentDbfs);
  // 空指针/零长度同样按"测不出来"处理，不许除零。
  const auto empty = MeasurePcm(nullptr, 0);
  CHECK_EQ(empty.rms_dbfs, kSilentDbfs);
  // 幅度 1（16 bit 的最低位）远低于 -90 dBFS：边界上不许回 NaN/inf。
  std::int16_t single[1] = {1};
  const auto tiny = MeasurePcm(single, 1);
  CHECK(tiny.rms_dbfs < -90.0);
  CHECK(tiny.rms_dbfs >= kSilentDbfs);
}

TEST(audio_timing_level_distinguishes_rms_from_peak) {
  // 满刻度方波：RMS 与峰值都是满刻度（0 dBFS）。
  std::int16_t square[64];
  for (int index = 0; index < 64; ++index) {
    square[index] = (index % 2 == 0) ? 32767 : -32767;
  }
  const auto square_level = MeasurePcm(square, 64);
  CHECK(square_level.peak_dbfs > -0.1);
  CHECK(square_level.rms_dbfs > -0.1);
  // 半满刻度方波：RMS 与峰值都低 6 dB。
  for (int index = 0; index < 64; ++index) {
    square[index] = (index % 2 == 0) ? 16384 : -16384;
  }
  const auto half = MeasurePcm(square, 64);
  CHECK(half.peak_dbfs < -5.9 && half.peak_dbfs > -6.1);
  CHECK(half.rms_dbfs < -5.9 && half.rms_dbfs > -6.1);
  // 一个 1 kHz 正弦（幅度 0.5 满刻度）：峰值 -6 dBFS，RMS -9 dBFS。
  // 两个数差 3 dB 是正弦的固有值，把它钉住才能守住"RMS 不是峰值"这条口径。
  std::int16_t sine[480];
  for (int index = 0; index < 480; ++index) {
    const double phase = 2.0 * 3.14159265358979323846 * 1000.0 * index / 48000.0;
    sine[index] = static_cast<std::int16_t>(16384.0 * std::sin(phase));
  }
  const auto sine_level = MeasurePcm(sine, 480);
  CHECK(sine_level.peak_dbfs < -5.8 && sine_level.peak_dbfs > -6.2);
  CHECK(sine_level.rms_dbfs < -8.7 && sine_level.rms_dbfs > -9.3);
}

TEST(audio_timing_gain_never_clips_silently) {
  // 0 dB：一个样本都不许变。
  std::int16_t pcm[4] = {1000, -1000, 20000, -20000};
  const auto unity = ApplyGain(pcm, 4, 0.0);
  CHECK_EQ(unity.applied_db, 0.0);
  CHECK_EQ(pcm[2], static_cast<std::int16_t>(20000));
  // 衰减精确执行：-6 dB 后 20000 → 10024（20000×10^-0.3，取整误差 ±1）。
  const auto attenuated = ApplyGain(pcm, 4, -6.0);
  CHECK(attenuated.limited_blocks == 0);
  CHECK(attenuated.clipped_samples == 0);
  CHECK(attenuated.applied_db < -5.9 && attenuated.applied_db > -6.1);
  CHECK(pcm[2] > 10022 && pcm[2] < 10026);

  // +12 dB 而峰值已到 0.61 满刻度：会削顶 → 必须限幅。实际值必须低于请求值，
  // 削顶样本必须是 0（限幅就是不削顶），并且这一块要被记成"没能加到请求值"。
  std::int16_t loud[4] = {20000, -20000, 100, 0};
  const auto limited = ApplyGain(loud, 4, 12.0);
  CHECK(limited.limited_blocks == 1);
  CHECK(limited.clipped_samples == 0);
  CHECK(limited.applied_db < 12.0);
  CHECK(limited.applied_db > 3.0);
  CHECK(loud[0] <= 32767);

  // 安静段（峰值很低）按请求值精确加：这里不该出现限幅。
  std::int16_t quiet[4] = {100, -100, 50, 0};
  const auto amplified = ApplyGain(quiet, 4, 12.0);
  CHECK(amplified.limited_blocks == 0);
  CHECK(amplified.applied_db > 11.9 && amplified.applied_db < 12.1);
  CHECK(quiet[0] > 395 && quiet[0] < 405);

  // 全静音：乘多少都还是 0，如实报"按请求加了"，不许报限幅（否则日志里会一直有噪声）。
  std::int16_t silent[4] = {0, 0, 0, 0};
  const auto on_silence = ApplyGain(silent, 4, 18.0);
  CHECK(on_silence.limited_blocks == 0);
  CHECK(on_silence.applied_db > 17.9);

  // AmplitudeToDbfs 的边界：>=0 与负值都回地板，不许回 -inf/NaN。
  CHECK_EQ(AmplitudeToDbfs(0.0), kSilentDbfs);
  CHECK_EQ(AmplitudeToDbfs(-1.0), kSilentDbfs);
  CHECK(AmplitudeToDbfs(1.0) > -0.01);
}

// 自动增益（COL-230）：把「源就小」抬到接近满刻度，且不许抬过头、不许把响的压小。
//
// 现场分解：播放轨确实在媒体流上（volume_control_stream=3），客户端峰值与宿主发出来的
// 一模一样（-12.0 对 -12.0）——链路没压它，是麦克风本身就低。媒体音量顶格时音量键只能
// 往小调，用户看到的就是「调不动」。
TEST(audio_timing_agc_raises_quiet_input_to_target) {
  AudioAgc agc;
  // -24 dBFS 峰值的输入（幅度 0.063 满刻度）→ 目标 -3 dBFS，差 21 dB，被 +18 dB 上限截住。
  std::int16_t quiet[64];
  for (int index = 0; index < 64; ++index) {
    quiet[index] = (index % 2 == 0) ? 2064 : -2064;
  }
  double applied = 0.0;
  // 平滑是逐块推进的：跑 20 块（约 0.4 s）让它收敛到上限。
  for (int block = 0; block < 20; ++block) {
    for (int index = 0; index < 64; ++index) {
      quiet[index] = (index % 2 == 0) ? 2064 : -2064;
    }
    applied = agc.Process(quiet, 64, 0.0).applied_db;
  }
  CHECK(applied > 17.0 && applied <= AudioAgc::kMaxGainDb + 0.01);
  CHECK(agc.gainDb() > 17.0);
  // 抬过之后峰值明显上去了（不许"报了增益但样本没变"）。
  const auto level = MeasurePcm(quiet, 64);
  CHECK(level.peak_dbfs > -8.0);
}

TEST(audio_timing_agc_never_turns_loud_input_down_and_respects_manual_offset) {
  AudioAgc agc;
  // 已经是 -1 dBFS：自动增益必须回 0（只抬不放），手动值原样叠加。
  std::int16_t loud[64];
  for (int block = 0; block < 10; ++block) {
    for (int index = 0; index < 64; ++index) {
      loud[index] = (index % 2 == 0) ? 29200 : -29200;
    }
    (void)agc.Process(loud, 64, 0.0);
  }
  CHECK(agc.gainDb() < 0.5);
  // 手动 -6 dB 在自动增益之上照样生效（内容仍然够响，自动那一份是 0）。
  std::int16_t pcm[64];
  for (int index = 0; index < 64; ++index) {
    pcm[index] = (index % 2 == 0) ? 29200 : -29200;
  }
  const auto manual = agc.Process(pcm, 64, -6.0);
  CHECK(manual.applied_db < -5.0 && manual.applied_db > -7.0);
}

TEST(audio_timing_agc_leaves_silence_alone) {
  // 全静音不许被放大成底噪轰鸣：目标增益在这里必须是 0，不是 +18。
  AudioAgc agc;
  std::int16_t silence[64] = {0};
  for (int block = 0; block < 50; ++block) {
    const auto result = agc.Process(silence, 64, 0.0);
    CHECK(result.limited_blocks == 0);
  }
  CHECK(agc.gainDb() < 0.01);
}

TEST(audio_timing_agc_reset_forgets_previous_envelope) {
  AudioAgc agc;
  std::int16_t quiet[32];
  for (int index = 0; index < 32; ++index) {
    quiet[index] = (index % 2 == 0) ? 1000 : -1000;
  }
  for (int block = 0; block < 10; ++block) {
    (void)agc.Process(quiet, 32, 0.0);
  }
  CHECK(agc.gainDb() > 1.0);
  agc.Reset();
  CHECK(agc.gainDb() == 0.0);
}
