// 媒体出口在 MinGW 测试可执行文件里的替身（只给测试用）。
//
// 为什么必须有它：`RunClient`/`RunVideoClient` 编在同一个 TU（client_runner.cpp），
// `RunHost` 又会引用编码器工厂，所以只要链接了它们，这些平台入口就必须有定义 ——
// 而平台实现（win_media/decoder_mf.cpp、encoder_mf.cpp、audio_encoder_mf.cpp）不进
// MinGW 的 common 构建。
//
// 为什么视频解码替身是"如实说不支持"而不是假装能用：用到它的用例走的是**明文回声**，
// 这个出口一次都不会被调用。替成 NotSupported 之后，真有人在这个目标上启用视频接收会
// 当场看到明确的失败，而不是"链不上"或者更糟的"假装解出来了"。与 tls_stub.cpp 同一条口径。
//
// 音频编码器不同：`audio_session_test` 的「mic 推流中请求 loopback 被拒」要真跑 RunHost
// 起一路 mic，宿主必须能建起编码器并回带 ASC 的 Streaming。这里给一个最小替身（只回
// ASC、不出包），让那条状态机判据在 nycdesk_tests 里也能跑。

#include "nycdesk/media/audio_encoder.hpp"
#include "nycdesk/media/decoder.hpp"
#include <atomic>

#include "nycdesk/media/encoder.hpp"
#include "encoder_stub.hpp"

namespace nycdesk {
namespace media {

namespace {

std::atomic<bool> g_stub_encoder_available{false};
std::atomic<bool> g_stub_decoder_available{false};

// 只记账、不出帧：Configure/Decode/Flush 恒 Ok，TakeFrame 恒 NotFound。不凭空造帧，
// 免得干扰用例对"收到多少帧"的断言。
class StubDecoder final : public VideoDecoder {
 public:
  Status Configure(const DecoderConfig& config) override { return ValidateDecoderConfig(config); }
  Status Decode(ByteSpan /*annexb*/, std::uint64_t /*pts_us*/) override { return Status::Ok; }
  Status TakeFrame(DecodedFrame* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    return Status::NotFound;
  }
  Status Flush() override { return Status::Ok; }
  EncoderCaps caps() const override {
    EncoderCaps caps{};
    caps.h264 = true;
    return caps;
  }
  void Shutdown() override {}
};

}  // namespace

Status CreateVideoDecoder(const DecoderConfig& config, VideoDecoder** out) {
  if (out != nullptr) {
    *out = nullptr;
  }
  if (out == nullptr || !g_stub_decoder_available.load()) {
    return Status::NotSupported;
  }
  *out = new StubDecoder();
  return IsOk((*out)->Configure(config)) ? Status::Ok : Status::Internal;
}

namespace {

// 只记账、不出包：Encode 恒 Ok，TakePacket 恒 NotFound。这样"预热/会话能建起编码器"
// 这一半可以被断言，同时不会凭空造出码流去干扰别的用例。
class StubEncoder final : public VideoEncoder {
 public:
  Status Configure(const EncoderConfig& config) override {
    const Status valid = ValidateEncoderConfig(config);
    if (!IsOk(valid)) {
      return valid;
    }
    config_ = config;
    return Status::Ok;
  }
  Status Encode(ByteSpan /*bgra*/, std::uint32_t /*stride*/, std::uint64_t /*pts_us*/) override {
    return Status::Ok;
  }
  Status TakePacket(EncodedPacket* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    return Status::NotFound;
  }
  Status SetTargetBitrate(std::uint32_t /*kbps*/) override { return Status::Ok; }
  Status RequestKeyframe() override { return Status::Ok; }
  EncoderKind kind() const override { return EncoderKind::MfSoftware; }
  EncoderCaps caps() const override {
    EncoderCaps caps{};
    caps.h264 = true;
    caps.hardware = false;
    caps.max_width = config_.width;
    caps.max_height = config_.height;
    return caps;
  }
  void Shutdown() override {}

 private:
  EncoderConfig config_{};
};

}  // namespace

Status CreateVideoEncoder(const EncoderConfig& config, VideoEncoder** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (!g_stub_encoder_available.load()) {
    return Status::NotSupported;
  }
  *out = new StubEncoder();
  return IsOk((*out)->Configure(config)) ? Status::Ok : Status::Internal;
}

namespace {

// 最小 AAC 编码器替身：Configure 校验参数，ASC 固定 48k 立体声 LC（0x11 0x88），
// Encode 只回 Ok、不出包。只给「宿主能起流并回报 Streaming」这类状态机判据用。
class StubAudioEncoder final : public AudioEncoder {
 public:
  Status Configure(const AudioEncoderConfig& config) override {
    const Status valid = ValidateAudioEncoderConfig(config);
    if (!IsOk(valid)) {
      return valid;
    }
    configured_ = true;
    return Status::Ok;
  }
  Status Encode(ByteSpan /*pcm_s16le*/, std::uint32_t /*frames*/, std::uint64_t /*pts_us*/) override {
    return configured_ ? Status::Ok : Status::Internal;
  }
  Status TakePacket(AudioEncodedPacket* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    return Status::NotFound;
  }
  Status AudioSpecificConfig(std::vector<std::uint8_t>* out) const override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    out->assign({0x11, 0x88});
    return Status::Ok;
  }
  std::string_view kind() const override { return "stub_aac"; }
  void Shutdown() override { configured_ = false; }

 private:
  bool configured_{false};
};

}  // namespace

Status CreateAudioEncoder(const AudioEncoderConfig& config, AudioEncoder** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = new StubAudioEncoder();
  if (!IsOk((*out)->Configure(config))) {
    delete *out;
    *out = nullptr;
    return Status::InvalidArgument;
  }
  return Status::Ok;
}

}  // namespace media

namespace test {

void SetStubEncoderAvailable(bool available) { media::g_stub_encoder_available.store(available); }

bool StubEncoderAvailable() { return media::g_stub_encoder_available.load(); }

void SetStubDecoderAvailable(bool available) { media::g_stub_decoder_available.store(available); }

bool StubDecoderAvailable() { return media::g_stub_decoder_available.load(); }

}  // namespace test
}  // namespace nycdesk
