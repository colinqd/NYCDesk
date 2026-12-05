// Windows AAC 编码：Media Foundation 的 AAC Encoder MFT（schema_rev 24，NYCD-154）。
//
// 为什么选 MF 的 AAC Encoder，而不是引第三方库：本轮明确不许引入第三方依赖；而 Windows 自
// Win7 起自带这个 MFT，Android 的 MediaCodec 直接吃 `audio/mp4a-latm`。两端各用OS/系统自带的
// 编解码器，是这条路上唯一不需要新增依赖的组合。
//
// 为什么交付 **raw AAC + AudioSpecificConfig（ASC）**，而不是 ADTS：
//   * ASC 是**流的属性**（随 audio_state 发一次），每帧不必重复 7 字节 ADTS 头；
//   * Android 建 MediaCodec 要的正是 csd-0 = ASC，原样喂即可；
//   * ADTS 各家解码器对 sync/CRC 的容错不同，raw 与 MP4 里的写法一致，是最稳的一侧。
//   MF AAC Encoder 的输出类型里 MF_MT_USER_DATA 就是 ASC，取出来直接给客户端。
//
// 攒帧（1024 样本一帧）与 ASC 的解析在 common：`AacPcmFramer` / `ParseAacLcAsc`。
// 本文件只做「把这些 PCM 送进 MFT、把 MFT 的输出搬出来」—— 与 encoder_mf.cpp 共用
// mf_common.hpp 的样本/输出泵，不再手抄一份（那是同一条 MFT 协议的第二套实现）。
//
// 线程语义：Encode / TakePacket / Configure 由同一线程串行调用（与 VideoEncoder 同一条约定）。

#include "mf_common.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "nycdesk/media/audio_encoder.hpp"
#include "win_internal.hpp"

namespace nycdesk {
namespace media {
namespace {

using mf_detail::ComPtr;

constexpr std::uint32_t kAacProfileLc = 0x29;  // AAC-LC（HE-AAC v1/v2 的取值是 0x2B/0x5B）
constexpr const char* kTag = "audio_encoder";

// AAC 编码器的输出类型（PCM → AAC）。
Status MakeAacInputType(const AudioEncoderConfig& config, ComPtr<IMFMediaType>* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  ComPtr<IMFMediaType> type;
  HRESULT hr = ::MFCreateMediaType(type.GetAddressOf());
  if (SUCCEEDED(hr)) {
    hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, config.channels);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, config.sample_rate);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,
                         static_cast<UINT32>(config.channels) * 2u);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,
                         static_cast<UINT32>(config.sample_rate) * config.channels * 2u);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, 1);
  }
  if (FAILED(hr)) {
    return mf_detail::FromHr(hr);
  }
  *out = type;
  return Status::Ok;
}

Status MakeAacOutputType(const AudioEncoderConfig& config, ComPtr<IMFMediaType>* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  ComPtr<IMFMediaType> type;
  HRESULT hr = ::MFCreateMediaType(type.GetAddressOf());
  if (SUCCEEDED(hr)) {
    hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, config.channels);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, config.sample_rate);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, config.bitrate_kbps * 1000u / 8u);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, kAacProfileLc);
  }
  if (SUCCEEDED(hr)) {
    // payload type = 0 → raw AAC（1 = ADTS）。见文件头为什么选 raw。
    hr = type->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
  }
  if (FAILED(hr)) {
    return mf_detail::FromHr(hr);
  }
  *out = type;
  return Status::Ok;
}

class MfAacEncoder final : public AudioEncoder {
 public:
  MfAacEncoder() = default;
  ~MfAacEncoder() override { Shutdown(); }

  MfAacEncoder(const MfAacEncoder&) = delete;
  MfAacEncoder& operator=(const MfAacEncoder&) = delete;

  Status Configure(const AudioEncoderConfig& config) override {
    const Status valid = ValidateAudioEncoderConfig(config);
    if (!IsOk(valid)) {
      return valid;
    }
    if (configured_ && config.sample_rate == config_.sample_rate &&
        config.channels == config_.channels && config.bitrate_kbps == config_.bitrate_kbps) {
      return Status::Ok;  // 幂等
    }
    ReleaseTransform();
    config_ = config;
    const Status created = CreateTransform(config);
    if (!IsOk(created)) {
      return created;
    }
    framer_.Reset();
    packets_.clear();
    next_frame_id_ = 0;
    configured_ = true;
    return Status::Ok;
  }

  Status Encode(ByteSpan pcm_s16le, std::uint32_t frames, std::uint64_t pts_us) override {
    if (!configured_) {
      return Status::Internal;
    }
    if (frames == 0 || pcm_s16le.data == nullptr ||
        pcm_s16le.size < static_cast<std::size_t>(frames) * sizeof(std::int16_t)) {
      return Status::InvalidArgument;
    }
    framer_.Push(reinterpret_cast<const std::int16_t*>(pcm_s16le.data), frames, pts_us,
                 config_.sample_rate);
    std::uint64_t frame_pts_us = 0;
    while (framer_.TakeFrame(&frame_pcm_, &frame_pts_us)) {
      const Status fed = FeedFrame(frame_pts_us);
      if (!IsOk(fed)) {
        return fed;
      }
    }
    return Status::Ok;
  }

  Status TakePacket(AudioEncodedPacket* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    if (packets_.empty()) {
      return Status::NotFound;
    }
    const Packet& packet = packets_.front();
    out->data = packet.data.data();
    out->size = packet.data.size();
    out->frames = kAacFrameSamples;
    out->pts_us = packet.pts_us;
    out->frame_id = packet.frame_id;
    packets_.erase(packets_.begin());
    return Status::Ok;
  }

  Status AudioSpecificConfig(std::vector<std::uint8_t>* out) const override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    if (asc_.empty()) {
      // 拿不到 ASC 时**不许**猜一个（猜错 = 对端解不出声），如实说不支持。
      return Status::NotSupported;
    }
    *out = asc_;
    return Status::Ok;
  }

  std::string_view kind() const override { return "mf_aac"; }

  void Shutdown() override {
    ReleaseTransform();
    configured_ = false;
    framer_.Reset();
    packets_.clear();
    asc_.clear();
  }

 private:
  struct Packet {
    std::vector<std::uint8_t> data;
    std::uint64_t pts_us{0};
    std::uint32_t frame_id{0};
  };

  void ReleaseTransform() {
    if (transform_ != nullptr) {
      (void)transform_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
      transform_.Reset();
    }
    // AcquireMf 的计数在进程级：这里只释放 MFT，不 MFShutdown —— 同进程里可能还有
    // 摄像头/桌面编码器在用 MF，ME 的引用计数由它们的实例各自持有。
  }

  Status CreateTransform(const AudioEncoderConfig& config) {
    const Status mf = mf_detail::AcquireMf();
    if (!IsOk(mf)) {
      return mf;
    }
    const Status activated = mf_detail::ActivateSyncTransformWithFlags(
        MFT_CATEGORY_AUDIO_ENCODER, MFAudioFormat_PCM, MFAudioFormat_AAC,
        MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &transform_, nullptr, nullptr,
        MFMediaType_Audio);
    if (!IsOk(activated)) {
      std::fprintf(stderr, "[nycdesk][audio_encoder] no AAC encoder MFT\n");
      return Status::NotSupported;
    }

    ComPtr<IMFMediaType> input_type;
    ComPtr<IMFMediaType> output_type;
    Status step = MakeAacInputType(config, &input_type);
    if (IsOk(step)) {
      step = MakeAacOutputType(config, &output_type);
    }
    if (!IsOk(step)) {
      ReleaseTransform();
      return step;
    }
    long hr = 0;
    step = mf_detail::SetInputTypeVerified(transform_.Get(), input_type.Get(), kTag, "SetInputType",
                                           &hr);
    if (IsOk(step) && FAILED(hr)) {
      step = Status::NotSupported;
    }
    if (IsOk(step)) {
      hr = transform_->SetOutputType(0, output_type.Get(), 0);
      if (FAILED(hr)) {
        std::fprintf(stderr, "[nycdesk][audio_encoder] SetOutputType failed hr=0x%08lX\n",
                     static_cast<unsigned long>(hr));
        step = Status::NotSupported;
      }
    }
    if (IsOk(step)) {
      step = ReadAsc();
    }
    if (!IsOk(step)) {
      ReleaseTransform();
      return step;
    }
    long raw = 0;
    const Status streaming = mf_detail::StartStreaming(transform_.Get(), &raw);
    if (!IsOk(streaming)) {
      ReleaseTransform();
      return streaming;
    }
    return Status::Ok;
  }

  // 从协商后的输出类型里读 ASC（MF_MT_USER_DATA）。没有它客户端就建不起解码器。
  Status ReadAsc() {
    ComPtr<IMFMediaType> current;
    const HRESULT hr = transform_->GetOutputCurrentType(0, current.GetAddressOf());
    if (FAILED(hr) || current == nullptr) {
      return Status::Internal;
    }
    UINT32 size = 0;
    if (FAILED(current->GetBlobSize(MF_MT_USER_DATA, &size)) || size == 0) {
      return Status::NotSupported;
    }
    std::vector<std::uint8_t> blob(size);
    if (FAILED(current->GetBlob(MF_MT_USER_DATA, blob.data(), size, nullptr))) {
      return Status::Internal;
    }
    // 不是 AAC-LC 时 parser 返回 false：宁可报不支持，也不要让客户端拿一份解不对的配置。
    return ParseAacLcAsc(blob.data(), blob.size(), &asc_) ? Status::Ok : Status::NotSupported;
  }

  Status FeedFrame(std::uint64_t pts_us) {
    if (transform_ == nullptr) {
      return Status::Internal;
    }
    const std::size_t bytes = frame_pcm_.size() * sizeof(std::int16_t);
    ComPtr<IMFSample> sample;
    const Status made = mf_detail::MakeSampleFromBytes(
        reinterpret_cast<const std::uint8_t*>(frame_pcm_.data()), bytes, pts_us, &sample);
    if (!IsOk(made)) {
      return made;
    }
    // 时长要带上：ProcessOutput 靠它给每包一个正确的 SampleTime/Duration。
    const LONGLONG duration =
        static_cast<LONGLONG>(kAacFrameSamples) * 10000000ll / config_.sample_rate;
    (void)sample->SetSampleDuration(duration);
    long last_hresult = 0;
    const Status submitted = mf_detail::SubmitFrame(
        transform_.Get(), sample.Get(), kTag, &last_hresult, [this]() { (void)DrainOutput(); });
    if (!IsOk(submitted)) {
      std::fprintf(stderr, "[nycdesk][audio_encoder] ProcessInput failed hr=0x%08lX\n",
                   static_cast<unsigned long>(last_hresult));
      return submitted;
    }
    const Status drained = DrainOutput();
    // 没有输出是正常的（编码器内部还在攒），不能把 NotFound 当成 Encode 失败丢给上层。
    return drained == Status::NotFound ? Status::Ok : drained;
  }

  Status DrainOutput() {
    for (int attempt = 0; attempt < 2; ++attempt) {
      const mf_detail::OutputFetch fetched = mf_detail::FetchOutput(
          transform_.Get(), kTag, [this](DWORD cb_size, IMFSample** sample) -> Status {
            if (output_sample_) {
              *sample = output_sample_.Get();
              return Status::Ok;
            }
            const Status created = mf_detail::CreateMemorySample(
                std::max<std::size_t>(cb_size, 4096u), &output_sample_, nullptr);
            if (!IsOk(created)) {
              return created;
            }
            *sample = output_sample_.Get();
            return Status::Ok;
          });
      if (fetched.kind == mf_detail::OutputKind::kStreamChange) {
        // 编码器换了输出类型（码率/帧长协商）：重新读 ASC 并继续。
        ComPtr<IMFMediaType> available;
        if (SUCCEEDED(transform_->GetOutputAvailableType(0, 0, available.GetAddressOf())) &&
            available != nullptr) {
          (void)transform_->SetOutputType(0, available.Get(), 0);
        }
        const Status asc = ReadAsc();
        if (!IsOk(asc)) {
          return asc;
        }
        continue;
      }
      IMFSample* sample = nullptr;
      const Status taken = mf_detail::TakeFrameSample(&fetched, &sample);
      if (!IsOk(taken)) {
        return taken;
      }
      DWORD length = 0;
      if (FAILED(sample->GetTotalLength(&length)) || length == 0) {
        return Status::Ok;
      }
      ComPtr<IMFMediaBuffer> buffer;
      if (FAILED(sample->ConvertToContiguousBuffer(buffer.GetAddressOf()))) {
        return Status::Internal;
      }
      BYTE* data = nullptr;
      if (FAILED(buffer->Lock(&data, nullptr, nullptr))) {
        return Status::Internal;
      }
      Packet packet{};
      packet.data.assign(data, data + length);
      (void)buffer->Unlock();
      LONGLONG sample_time = 0;
      if (SUCCEEDED(sample->GetSampleTime(&sample_time)) && sample_time >= 0) {
        packet.pts_us = static_cast<std::uint64_t>(sample_time) / 10ull;
      } else {
        // 编码器没给时间：按帧号折算（与喂进去的 pts 同一条算术），绝不留 0 ——
        // 0 会让对端的抖动缓冲把所有包当成"同时到达"。
        packet.pts_us = static_cast<std::uint64_t>(next_frame_id_) * kAacFrameSamples * 1000000ull /
                        config_.sample_rate;
      }
      packet.frame_id = next_frame_id_++;
      packets_.push_back(std::move(packet));
      if ((fetched.request.data.dwStatus & MFT_OUTPUT_DATA_BUFFER_INCOMPLETE) == 0) {
        return Status::Ok;
      }
    }
    return Status::Ok;
  }

  AudioEncoderConfig config_{};
  ComPtr<IMFTransform> transform_;
  ComPtr<IMFSample> output_sample_;
  AacPcmFramer framer_;
  std::vector<std::int16_t> frame_pcm_;
  std::vector<Packet> packets_;
  std::vector<std::uint8_t> asc_;
  std::uint32_t next_frame_id_{0};
  bool configured_{false};
};

}  // namespace

Status CreateAudioEncoder(const AudioEncoderConfig& config, AudioEncoder** out) {
  return mf_detail::CreatePlatformInstance<AudioEncoder, MfAacEncoder>(config, out);
}

}  // namespace media
}  // namespace nycdesk
