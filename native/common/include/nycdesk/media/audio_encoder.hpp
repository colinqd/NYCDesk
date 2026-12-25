// AAC 编码器接口（schema_rev 24）：把 48 kHz 立体声 PCM 编成 raw AAC-LC 帧 + ASC。
//
// 分层纪律与 VideoEncoder 一致：
//   * **接口在 common**，平台实现各一份（Windows：native/win_media/audio_encoder_mf.cpp，
//     Media Foundation 的 AAC Encoder MFT）；
//   * 码率/块大小/时长的策略由上层决定，本接口只做「喂 PCM、取 AAC 帧」；
//   * 本接口不暴露任何 COM/MFT 句柄，上层只能看到 POD 与本类。
//
// 为什么选 AAC-LC 而不是 Opus/PCM：
//   * 主控端是 Android，MediaCodec 直接吃 `audio/mp4a-latm`；Opus 要另装解码器或走
//     MediaExtractor 的容器路径，而本轮不许引入第三方库；
//   * 默认 128 kbps 立体声 AAC-LC 对语音/音乐足够，一帧 21.3 ms（1024 样本）正好落在 60–120 ms
//     抖动缓冲的 3–6 帧范围里。
//
// 为什么交付 **raw 帧 + AudioSpecificConfig** 而不是 ADTS：ASC 是流的属性（随 audio_state
// 发一次），每帧不必带 7 字节 ADTS 头；Android 的 `csd-0` 就是 ASC，原样喂。
//
// 线程与生命周期语义：
//   * 一个 AudioEncoder 实例**不是线程安全的**：Encode / TakePacket / Configure 由同一线程串行调用。
//   * Encode 与 TakePacket 都**非阻塞**：Encode 在内部待编缓冲够了一帧时才会真正送进编码器；
//     TakePacket 在暂无输出时返回 Status::NotFound（「现在没有」不是错误）。
//   * TakePacket 返回的 data 指向**编码器内部缓冲**，只保证在下一次 Encode 之前有效。
//   * Shutdown 幂等；调用后除 Shutdown 外所有方法返回 Status::Internal。

#ifndef NYCDESK_MEDIA_AUDIO_ENCODER_HPP_
#define NYCDESK_MEDIA_AUDIO_ENCODER_HPP_

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/audio.hpp"

namespace nycdesk {
namespace media {

// 一个 AAC 编码帧的样本数（AAC-LC 的 MDCT 窗长，标准固定值）。
inline constexpr std::uint32_t kAacFrameSamples = 1024;

struct AudioEncoderConfig {
  std::uint16_t sample_rate{kAudioSampleRate};
  std::uint8_t channels{kAudioChannels};
  std::uint32_t bitrate_kbps{kAudioDefaultKbps};
};

inline Status ValidateAudioEncoderConfig(const AudioEncoderConfig& config) {
  if (config.sample_rate != kAudioSampleRate || config.channels != kAudioChannels ||
      config.bitrate_kbps < kAudioMinKbps || config.bitrate_kbps > kAudioMaxKbps) {
    return Status::InvalidArgument;
  }
  return Status::Ok;
}

struct AudioEncodedPacket {
  const std::uint8_t* data{nullptr};  // 编码器内部缓冲，下一次 Encode 前有效
  std::size_t size{0};
  // 本帧的**样本数**（当前恒为 kAacFrameSamples）。时长由它和采样率算出来，
  // 而不是由编码器回填一个毫秒数 —— 毫秒是整数，累加必然漂移。
  std::uint32_t frames{0};
  std::uint64_t pts_us{0};  // 本帧第一个样本的时间戳（与送入 Encode 的累加值一致）
  std::uint32_t frame_id{0};  // 自增序号（0 起）
};

class AudioEncoder {
 public:
  virtual ~AudioEncoder() = default;

  // 重配（幂等）。相同参数重复调用返回 Ok 且不重建 MFT；参数非法返回 InvalidArgument。
  virtual Status Configure(const AudioEncoderConfig& config) = 0;

  // 送入 PCM（int16 LE，立体声交错）。实现内部攒够 kAacFrameSamples 个样本才送编码器：
  // 调用方按 10 ms 块喂即可，不必自己拼 1024 样本。
  virtual Status Encode(ByteSpan pcm_s16le, std::uint32_t frames, std::uint64_t pts_us) = 0;

  // 取一个已编码帧。非阻塞；暂无输出返回 Status::NotFound。
  virtual Status TakePacket(AudioEncodedPacket* out) = 0;

  // AudioSpecificConfig（Android 的 csd-0）。Configure 成功之后才有效。
  // 拿不到 ASC 说明编码器没配好，调用方**不许**猜一个（猜错 = 对方解不出声）。
  virtual Status AudioSpecificConfig(std::vector<std::uint8_t>* out) const = 0;

  // 解出来的 AAC-LC 帧时长（毫秒，取整）。只用于写进 audio_state.frame_ms 给客户端
  // 一个量级参考；逐帧的真实时长由 audio_timing.hpp 按样本数算。
  virtual std::uint16_t frame_ms() const {
    return static_cast<std::uint16_t>(kAacFrameSamples * 1000u / kAudioSampleRate);
  }

  // 本实现的名字（进日志）。平台层自己回答，不冒充别的品牌。
  virtual std::string_view kind() const { return "none"; }

  // 幂等释放。调用后实例仍可析构。
  virtual void Shutdown() = 0;
};

// PCM 攒帧：AAC-LC 的帧长固定是 [kAacFrameSamples] 个样本，而会话层按 10 ms（480 个）
// 一块喂。**攒帧这件事必须只有一份**：
//   * MFT 对“不是整帧”的输入行为在各个版本间不一致（拒绝或内部分块），
//     所以必须由我们自己喂整帧；
//   * 时长要按样本数算而不是累加毫秒整数（累加必然漂移）。
// 纯逻辑、零 OS 依赖，所以在 common 而不在平台层（可按确定时间轴单测）。
class AacPcmFramer {
 public:
  void Reset();

  // 追加 PCM（int16 立体声交错），[pts_us] 是这一块第一个样本的时间。
  void Push(const std::int16_t* samples, std::uint32_t frames, std::uint64_t pts_us,
            std::uint32_t sample_rate);

  // 正好攒出一整帧就取走：[out] 得到 [kAacFrameSamples] 个样本，
  // [out_pts_us] 是这一帧第一个样本的时间。不够整帧返回 false。
  bool TakeFrame(std::vector<std::int16_t>* out, std::uint64_t* out_pts_us);

  // 还没凑成帧的样本数（关机时丢不丢得看它）。
  std::size_t pending() const { return pending_.size(); }

 private:
  std::vector<std::int16_t> pending_;
  std::uint64_t base_pts_us_{0};
  bool has_base_{false};
  std::uint32_t sample_rate_{kAudioSampleRate};
};

// 从 MF 给出的 MF_MT_USER_DATA blob 里取 AAC-LC 的 ASC（Android 的 csd-0）。
//
// MF 在 blob 前面多塞了 12 字节（WAVEFORMATEX 尾部字段 + 编码器私有信息），
// ASC 是最后两字节；首字节高 5 位不是 2（LC）就算拿到了也不能给客户端
// （解不出声会被当成“对端麦克风坏了”去排查）。
bool ParseAacLcAsc(const std::uint8_t* blob, std::size_t size, std::vector<std::uint8_t>* out);

// 反向：把 ASC 包成 MF AAC 解码器输入类型要的 MF_MT_USER_DATA（12 字节 HEAACWAVEINFO 尾部 + ASC）。
// 只塞 ASC 本身时 SetInputType 直接拒（实测 "AAC decoder rejected the input format"）。
std::vector<std::uint8_t> BuildAacLcUserData(const std::vector<std::uint8_t>& asc);

// 平台实现入口（Windows：native/win_media/audio_encoder_mf.cpp；
// Linux：native/linux_media/audio_backend_linux.cpp 的 NotSupported）。
// 失败时 *out 保持 nullptr。
Status CreateAudioEncoder(const AudioEncoderConfig& config, AudioEncoder** out);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_AUDIO_ENCODER_HPP_
