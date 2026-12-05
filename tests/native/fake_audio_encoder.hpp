// 假 AAC 编码器 + 它的账（NYCD-154 的进程内替身）。
//
// 为什么需要它：真编码器是 Media Foundation 的 MFT，只在 MSVC 工程里链接得到，而本轮的
// 独立性断言（只开音频也出声 / 开视频不影响音频时序 / 关音频后视频不掉帧）必须在**真
// RunHost** 里观测 —— 那需要 viewport_ack_truth_tests 这个 MinGW 可执行文件里有一份
// AudioEncoder 实现。
//
// 它假装得尽可能**像真的**，否则断言会测到一个不存在的世界：
//   * 按 1024 样本攒帧（与 AAC-LC 一样），所以 10 ms 的 PCM 块要攒 3 块才出一包，
//     宿主那边"每拍都喂、不是每拍出包"的行为才被真的走过；
//   * pts 取本帧第一个样本的时间戳，frame_id 自增 —— 与 MF 实现的口径一致；
//   * ASC 由采样率/声道算出来（48k 单声道 LC = 0x11 0x88），不是写死的常量表。
//
// 它**不**假装的部分：包内容不是真 AAC。所以任何「解出来是否可听」的结论都不许用它，
// 那只能由真宿主 + 真客户端（或 Android 的 MediaCodec）回答。

#ifndef NYCDESK_TESTS_FAKE_AUDIO_ENCODER_HPP_
#define NYCDESK_TESTS_FAKE_AUDIO_ENCODER_HPP_

#include <cstdint>
#include <deque>
#include <string_view>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/audio_encoder.hpp"

namespace nycdesk {
namespace test {

/** 假编码器这一场的账：喂进去多少、出来多少、每包的时间戳。 */
struct AudioEncodeRecord {
  std::uint64_t encodes{0};        // Encode 被调的次数（= 10 ms 块数）
  std::uint64_t frames_in{0};      // 累计喂进去的样本数
  std::uint64_t packets{0};        // TakePacket 交付的包数
  std::uint64_t bytes{0};          // 交付的字节数
  std::vector<std::uint64_t> pts_us;  // 每包第一个样本的时间戳（按交付顺序）
  std::vector<std::uint32_t> frame_ids;
};

inline AudioEncodeRecord& MutableAudioRecord() {
  static AudioEncodeRecord record;
  return record;
}

inline void ResetAudioEncodeRecord() { MutableAudioRecord() = AudioEncodeRecord{}; }
inline AudioEncodeRecord ReadAudioEncodeRecord() { return MutableAudioRecord(); }

}  // namespace test

namespace media {

class FakeAacEncoder final : public AudioEncoder {
 public:
  Status Configure(const AudioEncoderConfig& config) override {
    if (!IsOk(ValidateAudioEncoderConfig(config))) {
      return ValidateAudioEncoderConfig(config);
    }
    config_ = config;
    // 48 kHz 单声道 AAC-LC 的 ASC：objectType=2(5b) | freqIdx=3(4b) | channels=1(4b) | 000
    // → 0b00010_0011_0001_000 = 0x11 0x88。别的采样率不在本轮范围（配置会被上面拒掉）。
    asc_ = {0x11, 0x88};
    configured_ = true;
    return Status::Ok;
  }

  Status Encode(ByteSpan pcm_s16le, std::uint32_t frames, std::uint64_t pts_us) override {
    if (!configured_) {
      return Status::Internal;
    }
    if (frames == 0 || pcm_s16le.data == nullptr) {
      return Status::InvalidArgument;
    }
    auto& record = test::MutableAudioRecord();
    ++record.encodes;
    record.frames_in += frames;
    if (pending_frames_ == 0) {
      pending_pts_us_ = pts_us;
    }
    pending_frames_ += frames;
    // 攒够一帧（1024 样本）才"编"一包：与 MF 的 AAC Encoder 对输入样本的要求同构。
    while (pending_frames_ >= kAacFrameSamples) {
      Queued queued{};
      queued.pts_us = pending_pts_us_;
      queued.frame_id = next_frame_id_++;
      queued.data.assign(32, 0x5A);  // 固定内容：本替身只回答"有没有帧在流"
      queue_.push_back(std::move(queued));
      pending_frames_ -= kAacFrameSamples;
      pending_pts_us_ += static_cast<std::uint64_t>(kAacFrameSamples) * 1000000ull /
                         config_.sample_rate;
    }
    return Status::Ok;
  }

  Status TakePacket(AudioEncodedPacket* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    if (queue_.empty()) {
      return Status::NotFound;
    }
    const Queued& front = queue_.front();
    scratch_ = front.data;
    out->data = scratch_.data();
    out->size = scratch_.size();
    out->frames = kAacFrameSamples;
    out->pts_us = front.pts_us;
    out->frame_id = front.frame_id;
    auto& record = test::MutableAudioRecord();
    ++record.packets;
    record.bytes += scratch_.size();
    record.pts_us.push_back(front.pts_us);
    record.frame_ids.push_back(front.frame_id);
    queue_.pop_front();
    return Status::Ok;
  }

  Status AudioSpecificConfig(std::vector<std::uint8_t>* out) const override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    *out = asc_;
    return Status::Ok;
  }

  std::string_view kind() const override { return "fake_aac"; }

  void Shutdown() override {
    queue_.clear();
    configured_ = false;
  }

 private:
  struct Queued {
    std::vector<std::uint8_t> data;
    std::uint64_t pts_us{0};
    std::uint32_t frame_id{0};
  };

  AudioEncoderConfig config_{};
  std::vector<std::uint8_t> asc_;
  bool configured_{false};
  std::deque<Queued> queue_;
  std::vector<std::uint8_t> scratch_;
  std::uint32_t pending_frames_{0};
  std::uint64_t pending_pts_us_{0};
  std::uint32_t next_frame_id_{0};
};

// 定义放在 viewport_ack_truth_test.cpp（那个可执行文件里放平台出口的替身，与
// CreateVideoEncoder 同一处）：写成 inline 时"没人调用"的 TU 不会产出符号，而宿主在
// 另一个 TU 里引用它 —— 链接期会报 undefined reference（实测栽过一次）。
Status CreateAudioEncoder(const AudioEncoderConfig& config, AudioEncoder** out);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_FAKE_AUDIO_ENCODER_HPP_
