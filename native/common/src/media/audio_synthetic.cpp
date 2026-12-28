// 合成麦克风：没有麦克风的机器（CI、服务器、临时机器）也能端到端验证第三路流。
//
// 与 camera_synthetic.cpp 同一条取舍：它是一台**没有麦克风的机器**，不是测试绕过产品逻辑
// 的后门 —— 默认拒绝、设备表、起停、编码、发送全都走与真实设备相同的那条路，只有
// 「PCM 从哪里来」不同。宿主必须显式 --audio-synthetic 才会创建它。
//
// 内容：440 Hz 正弦（约 -12 dBFS）+ 一个随块序号变化的最低有效位，所以
//   * 不是静音 —— 「宿主到底有没有在发数据」这件事在波形上就能看出来；
//   * 不是常量 —— 把 PCM 当成静音吞掉、或把同一块重复发、或重采样写错，都会改变波形；
//   * 幅度足够小 —— 用户真的把它播出来时不至于吓一跳。
//
// 节奏：按**真实时间**出块，每 10 ms 一块。为什么不能"每调一次交一块"：那样会话循环的
// 每一拍都会产出一帧，1 秒能产出几百帧，音频通道会被自己灌满，而"抖动"与"丢帧"这两件
// 要观测的事全部失真。时间由注入的 Clock 提供，测试可以精确推进。

#include "nycdesk/media/audio.hpp"

#include <cmath>
#include <cstring>
#include <utility>

#include "nycdesk/common/clock.hpp"

namespace nycdesk {
namespace media {
namespace {

constexpr double kToneHz = 440.0;
constexpr double kToneAmplitude = 0.25;  // 满幅 1.0 的 1/4 ≈ -12 dBFS
// 一次 Acquire 最多交多少块（80 ms）：够吸收主循环的抖动，又不至于把过期数据当正常数据交。
constexpr std::uint64_t kMaxBlocksPerAcquire = 8;

class SyntheticAudioCaptureBackend final : public AudioCaptureBackend {
 public:
  SyntheticAudioCaptureBackend(std::string audio_id, std::string name, bool is_default,
                               Clock* clock)
      : audio_id_(std::move(audio_id)),
        name_(std::move(name)),
        render_audio_id_(audio_id_ + ":render"),
        render_name_(name_ + " (render)"),
        is_default_(is_default),
        clock_(clock) {
    buffer_.assign(static_cast<std::size_t>(kAudioBlockFrames) * kMaxBlocksPerAcquire, 0);
  }

  Status Enumerate(std::vector<AudioDeviceInfo>* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    out->clear();
    // 两台各挂一类端点（PR-2，NYCD-433）：synthetic-mic（Capture）与
    // synthetic-speaker（Render）——「听扬声器」的 synthetic 端到端判据走后者，
    // 波形同源（同一只 440 Hz 振荡器），让 wire 路径与真实 loopback 同构。
    AudioDeviceInfo mic{};
    mic.audio_id = audio_id_;
    mic.name = name_;
    mic.is_default = is_default_;
    mic.endpoint = AudioEndpoint::Capture;
    out->push_back(std::move(mic));
    AudioDeviceInfo speaker{};
    speaker.audio_id = render_audio_id_;
    speaker.name = render_name_;
    speaker.is_default = is_default_;
    speaker.endpoint = AudioEndpoint::Render;
    out->push_back(std::move(speaker));
    return Status::Ok;
  }

  Status Start(const AudioCaptureRequest& request, std::uint16_t* actual_sample_rate,
               std::uint8_t* actual_channels, AudioStartOutcome* outcome) override {
    if (!BeginAudioStart(actual_sample_rate, actual_channels, outcome)) {
      return Status::InvalidArgument;
    }
    // 端点类型决定这台合成设备是谁：类型与 id 必须一致，与真实后端同一套纪律。
    // 无条件重启：synthetic 的 Stop/Start 幂等且代价为零（会话层换设备前也已 Stop）。
    (void)Stop();
    const std::string& expected_id =
        request.endpoint == AudioEndpoint::Render ? render_audio_id_ : audio_id_;
    if (!request.audio_id.empty() && request.audio_id != expected_id) {
      // 与真实后端一致：指定了一台不存在的设备就如实报「没这台设备」，不退回默认设备。
      *outcome = AudioStartOutcome::NoDevice;
      return Status::Ok;
    }
    *actual_sample_rate = kAudioSampleRate;
    *actual_channels = kAudioChannels;
    *outcome = AudioStartOutcome::Started;
    active_id_ = expected_id;
    running_ = true;
    phase_ = 0.0;
    block_index_ = 0;
    next_block_us_ = clock_ != nullptr ? clock_->NowUs() : 0;
    return Status::Ok;
  }

  Status Acquire(PcmBlock* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    if (!running_) {
      return Status::NotFound;
    }
    const std::uint64_t now_us = clock_ != nullptr ? clock_->NowUs() : 0;
    const std::uint64_t block_us = static_cast<std::uint64_t>(kAudioBlockMs) * 1000u;
    if (now_us < next_block_us_) {
      return Status::NotFound;  // 这一拍还没到下一块的时间：不是错误
    }
    // 落后多少就一次交多少块（上限 kMaxBlocksPerAcquire）：
    //   * 与 WASAPI 的行为一致 —— GetBuffer 一次性交出引擎这段时间攒下的全部帧；
    //   * 只交一块会让 10 ms 的采集被主循环的 15 ms 节拍拖慢，测出来的音频帧率是假的
    //     （实测 32 包/秒而不是 48）。
    std::uint64_t due = (now_us - next_block_us_) / block_us + 1u;
    if (due > kMaxBlocksPerAcquire) {
      // 落后太多（调试器/慢拍）：跳到最新一块而不是补发一整串过期数据 ——
      // 补发只会把延迟永久拉长，丢掉的时间由发送侧按序号跳空如实记账。
      due = kMaxBlocksPerAcquire;
      next_block_us_ = now_us;
    }
    const std::uint32_t frames = static_cast<std::uint32_t>(due) * kAudioBlockFrames;
    const double step = 2.0 * 3.14159265358979323846 * kToneHz / kAudioSampleRate;
    for (std::uint32_t index = 0; index < frames; ++index) {
      const double sample = std::sin(phase_) * kToneAmplitude;
      std::int16_t pcm = static_cast<std::int16_t>(sample * 32767.0);
      // 最低位带块序号：波形在演示上听不出来，但在「是不是同一块」的断言里是决定性的。
      pcm = static_cast<std::int16_t>((pcm & ~1) | (block_index_ & 1u));
      buffer_[index] = pcm;
      phase_ += step;
      if (index % kAudioBlockFrames == kAudioBlockFrames - 1u) {
        ++block_index_;
      }
    }
    if (phase_ > 2.0 * 3.14159265358979323846) {
      phase_ -= 2.0 * 3.14159265358979323846;
    }
    out->data = buffer_.data();
    out->frames = frames;
    out->timestamp_us = next_block_us_;
    next_block_us_ += static_cast<std::uint64_t>(due) * block_us;
    return Status::Ok;
  }

  bool TakeDeviceLost() override { return false; }

  Status Stop() override {
    running_ = false;
    return Status::Ok;
  }

  bool running() const override { return running_; }

 private:
  std::string audio_id_;
  std::string name_;
  // 合成扬声器（Render 端点）：id/name 独立派生，波形与麦克风同源。
  std::string render_audio_id_;
  std::string render_name_;
  bool is_default_{false};
  Clock* clock_{nullptr};
  bool running_{false};
  // 本次推流用的是哪台合成设备（mic / speaker 之一）。
  std::string active_id_;
  std::vector<std::int16_t> buffer_;
  std::uint64_t next_block_us_{0};
  std::uint64_t block_index_{0};
  double phase_{0.0};
};

}  // namespace

Status CreateSyntheticAudioCaptureBackend(AudioCaptureBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  // 没有注入时钟时用它自己的一只表：产品路径（--audio-synthetic 起宿主）不需要测试时钟，
  // 而测试要精确推进时用 tests/support 里的假后端（它自己接 FakeClock）。
  static SteadyClock process_clock;
  *out = new SyntheticAudioCaptureBackend("synthetic-mic",
                                          "Synthetic microphone (-audio-synthetic)",
                                          /*is_default=*/true, &process_clock);
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
