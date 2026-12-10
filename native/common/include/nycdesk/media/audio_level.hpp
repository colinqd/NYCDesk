// PCM 电平与增益（NYCD-198「声音听不清/太小声」那一半的判据层）。
//
// 为什么单独一层、且是 header-only：
//   * 用户的原话是「声音特别小」与「调大之后有杂音」，两句话对应两个**数值**——
//     采集到的 RMS 是多少 dBFS、增益加了多少 dB。这两个数不落到日志里，任何讨论都只能靠猜；
//   * 判据必须能被单测钉住（CREW：判据放进 1800 行的会话循环里就只能靠端到端猜），
//     而它又只有几十行纯算术，不值得为它多一个编译单元（`native/common` 每个 .cpp 都要
//     进 `native/win_media` 的手写清单）。
//
// 口径（三处都容易写错，写错之后数字看起来仍然"合理"）：
//   1. dBFS 是**相对满刻度**的，0 = 满刻度，负数 = 低于满刻度。静音不许报 0
//      （那等于报"最响"），本文用 [kSilentDbfs]。
//   2. RMS 必须先做平方平均再开方，且分母是**样本数**；拿峰值当 RMS 会把语音报高 10 dB 以上。
//   3. 增益是**线性幅度**乘 `10^(dB/20)`，不是乘 dB 本身。

#ifndef NYCDESK_MEDIA_AUDIO_LEVEL_HPP_
#define NYCDESK_MEDIA_AUDIO_LEVEL_HPP_

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace media {

// 静音与"测不出来"统一报这个值：-120 dBFS 已经远低于任何可听电平（16 bit 的地板是 -96 dBFS）。
inline constexpr double kSilentDbfs = -120.0;
// 16 bit PCM 的正满刻度。负方向能到 -32768，取 32767 作分母是刻意的：
// 用 -32768 当满刻度会让所有峰值电平差 0.0003 dB，不值得为它多一个分支。
inline constexpr double kFullScale = 32767.0;

/** 一块 PCM 的电平。两列都要：RMS 回答"听起来多响"，峰值回答"会不会削顶"。 */
struct PcmLevel {
  double rms_dbfs{kSilentDbfs};
  double peak_dbfs{kSilentDbfs};
};

/** 线性幅度 → dB。0 及以下按 [kSilentDbfs] 报，不许回 -inf 或 NaN（printf 出来是 `-inf`，读日志的人会误判）。 */
inline double AmplitudeToDbfs(double amplitude) noexcept {
  if (!(amplitude > 0.0)) {
    return kSilentDbfs;
  }
  const double dbfs = 20.0 * std::log10(amplitude);
  return dbfs < kSilentDbfs ? kSilentDbfs : dbfs;
}

/** 一块 PCM（交错、多声道）的电平；samples 是**样本数**（帧数 × 声道数）。 */
inline PcmLevel MeasurePcm(const std::int16_t* data, std::size_t samples) noexcept {
  PcmLevel level;
  if (data == nullptr || samples == 0) {
    return level;
  }
  double sum_squares = 0.0;
  double peak = 0.0;
  for (std::size_t index = 0; index < samples; ++index) {
    const double value = static_cast<double>(data[index]);
    sum_squares += value * value;
    const double magnitude = std::fabs(value);
    if (magnitude > peak) {
      peak = magnitude;
    }
  }
  const double rms = std::sqrt(sum_squares / static_cast<double>(samples));
  level.rms_dbfs = AmplitudeToDbfs(rms / kFullScale);
  level.peak_dbfs = AmplitudeToDbfs(peak / kFullScale);
  return level;
}

/**
 * 增益的应用结果。三列是「不许静默失真」这条要求本身：
 *   * requested_db 是用户要的，applied_db 是**实际**乘上去的 —— 两者不等就说明被限幅了；
 *   * limited_blocks 记「这一块因为会削顶而没能加到 requested」的次数；
 *   * clipped_samples 是兜底：限幅之后理论上恒为 0，非 0 就说明这一层有 bug 或输入溢出。
 */
struct GainResult {
  double applied_db{0.0};
  std::uint64_t limited_blocks{0};
  std::uint64_t clipped_samples{0};
};

/**
 * 原地施加增益，并按块峰值**自动限幅**到不削顶。
 *
 * 为什么限幅而不是硬削顶：语音的峰值因子很大（峰值比 RMS 高 12–18 dB），+12 dB 的固定增益
 * 会让每一句话的起音削平 —— 用户听到的是"噼啪"而不是"更响"。限幅把这一块的增益压到
 * 「峰值刚好到满刻度」，代价是响度不如用户要的那么大，但那个差额以 applied_db 与
 * limited_blocks 摆在日志里，用户可以据此选择换麦克风而不是继续加增益。
 *
 * 衰减（requested_db < 0）一律精确执行：它不可能削顶。
 */
inline GainResult ApplyGain(std::int16_t* data, std::size_t samples, double requested_db) noexcept {
  GainResult result;
  result.applied_db = requested_db;
  if (data == nullptr || samples == 0 || !(requested_db == requested_db)) {
    return result;  // 空块；NaN 请求也当作「没加」
  }
  if (requested_db <= 0.0) {
    if (requested_db > -0.005 && requested_db < 0.0) {
      result.applied_db = 0.0;  // 小于半个百分之一 dB 的衰减不值得乘一遍
      return result;
    }
    const double factor = std::pow(10.0, requested_db / 20.0);
    for (std::size_t index = 0; index < samples; ++index) {
      const double value = static_cast<double>(data[index]) * factor;
      data[index] = static_cast<std::int16_t>(std::lround(value));
    }
    return result;
  }
  if (requested_db < 0.005) {
    result.applied_db = 0.0;
    return result;
  }
  double peak = 0.0;
  for (std::size_t index = 0; index < samples; ++index) {
    const double magnitude = std::fabs(static_cast<double>(data[index]));
    if (magnitude > peak) {
      peak = magnitude;
    }
  }
  if (peak <= 0.0) {
    return result;  // 全静音：乘多少都还是 0，如实报"按请求加了"
  }
  double factor = std::pow(10.0, requested_db / 20.0);
  const double max_factor = kFullScale / peak;
  if (factor > max_factor) {
    factor = max_factor;
    result.limited_blocks = 1;
    result.applied_db = AmplitudeToDbfs(factor);
  }
  for (std::size_t index = 0; index < samples; ++index) {
    const double value = static_cast<double>(data[index]) * factor;
    if (value > kFullScale || value < -kFullScale - 1.0) {
      ++result.clipped_samples;
      data[index] = value > 0.0 ? static_cast<std::int16_t>(32767) : static_cast<std::int16_t>(-32768);
      continue;
    }
    data[index] = static_cast<std::int16_t>(std::lround(value));
  }
  return result;
}

/**
 * 自动增益（COL-230「音量偏小」的根因处置）。
 *
 * 用户的那句话「音量偏小，无法调整」在实测里的分解是：主控端的播放轨确实在媒体流上
 * （`volume_control_stream=3`）、解码后的峰值与宿主发出来的**一模一样**（-12.0 dBFS 对
 * -12.0 dBFS），也就是说链路上没有任何一级在压低它 —— 声音小是因为**麦克风送进来的
 * 电平本来就低**（笔记本内置麦常见 -35…-45 dBFS RMS），而媒体音量早就顶格，音量键只能
 * 往小调，用户看到的自然是「调不动」。
 *
 * 修法不能是"把播放音量乘个系数"（那同样会被顶格卡死），必须在**采集侧**把内容抬到
 * 接近满刻度：这样媒体音量放到中段就已经很响，音量键两个方向都有余量。
 *
 * 目标与边界：
 *   * 目标峰值 [kTargetPeakDbfs]（-3 dBFS）：留 3 dB 给爆破音与限幅器的四舍五入；
 *   * 最多抬 [kMaxGainDb]（+18 dB）：再高就是把底噪当内容放大（安静房间里会听到"嘶"）；
 *   * 只抬不放：内容本来就够响时增益回 0，不把本来就大的声音压小（那会让人觉得"忽大忽小"）；
 *   * 增益按块平滑：攻击快（跟得上突然变小的声音）、释放慢（不在句子间隙里泵动）。
 *
 * 与 [ApplyGain] 的关系：本类给出的 applied_db 仍走 ApplyGain 的限幅，所以"抬过头会削顶"
 * 这条永远不会发生 —— 抬不够时如实报 applied_db 与 limited_blocks。
 */
class AudioAgc {
 public:
  /** 目标峰值电平。 */
  static constexpr double kTargetPeakDbfs = -3.0;
  /** 最多抬多少 dB。+18 dB 已能把 -21 dBFS 的输入顶到目标。 */
  static constexpr double kMaxGainDb = 18.0;

  /** 攻击/释放系数（每块一步）：0.35 ≈ 3 块（60 ms）跟上，0.03 ≈ 1.5 s 回落。 */
  static constexpr double kAttack = 0.35;
  static constexpr double kRelease = 0.03;

  /**
   * 处理一块 PCM：算出这一块该加的增益并施加，返回**实际**施加值。
   *
   * @param manual_db 用户的 `--audio-gain-db`（手动偏移，默认 0）。手动值直接叠加在自动增益上，
   *                  于是"自动抬到目标"与"用户还要再响一点"是两件可以同时成立的事。
   */
  GainResult Process(std::int16_t* data, std::size_t samples, double manual_db) noexcept {
    GainResult result;
    if (data == nullptr || samples == 0) {
      result.applied_db = manual_db;
      return result;
    }
    const PcmLevel level = MeasurePcm(data, samples);
    double desired_db = 0.0;
    if (level.peak_dbfs > kSilentDbfs + 1.0) {
      desired_db = kTargetPeakDbfs - level.peak_dbfs;
      if (desired_db < 0.0) {
        desired_db = 0.0;  // 已经够响：只抬不放
      }
      if (desired_db > kMaxGainDb) {
        desired_db = kMaxGainDb;
      }
    }
    if (!have_gain_) {
      gain_db_ = desired_db;
      have_gain_ = true;
    } else if (desired_db > gain_db_) {
      gain_db_ += (desired_db - gain_db_) * kAttack;
    } else {
      gain_db_ += (desired_db - gain_db_) * kRelease;
    }
    const double applied_request = gain_db_ + manual_db;
    result = ApplyGain(data, samples, applied_request);
    if (result.applied_db > applied_request - 0.01) {
      result.applied_db = applied_request;  // ApplyGain 报的是它自己算的，这里以平滑后的值为准
    }
    return result;
  }

  /** 当前自动增益（dB，不含手动偏移）。诊断用。 */
  double gainDb() const noexcept { return have_gain_ ? gain_db_ : 0.0; }

  /** 起流/重开设备时复位：上一段的包络不该带到下一段。 */
  void Reset() noexcept {
    gain_db_ = 0.0;
    have_gain_ = false;
  }

 private:
  double gain_db_{0.0};
  bool have_gain_{false};
};

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_AUDIO_LEVEL_HPP_
