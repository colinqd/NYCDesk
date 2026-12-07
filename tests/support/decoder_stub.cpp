// 媒体出口在 MinGW 测试可执行文件里的替身（只给测试用）。
//
// 为什么必须有它：`RunClient`/`RunVideoClient` 编在同一个 TU（client_runner.cpp），
// `RunHost` 又会引用编码器工厂，所以只要链接了它们，这些平台入口就必须有定义 ——
// 而平台实现（win_media/decoder_mf.cpp、encoder_mf.cpp、audio_encoder_mf.cpp）不进
// MinGW 的 common 构建。
//
// 为什么替身是"如实说不支持"而不是假装能用：用到它的用例走的是**明文回声**，这个出口
// 一次都不会被调用。替成 NotSupported 之后，真有人在这个目标上启用视频接收会当场看到
// 明确的失败，而不是"链不上"或者更糟的"假装解出来了"。与 tls_stub.cpp 同一条口径。

#include "nycdesk/media/audio_encoder.hpp"
#include "nycdesk/media/decoder.hpp"
#include "nycdesk/media/encoder.hpp"

namespace nycdesk {
namespace media {

Status CreateVideoDecoder(const DecoderConfig& /*config*/, VideoDecoder** out) {
  if (out != nullptr) {
    *out = nullptr;
  }
  return Status::NotSupported;
}

Status CreateVideoEncoder(const EncoderConfig& /*config*/, VideoEncoder** out) {
  if (out != nullptr) {
    *out = nullptr;
  }
  return Status::NotSupported;
}

Status CreateAudioEncoder(const AudioEncoderConfig& /*config*/, AudioEncoder** out) {
  if (out != nullptr) {
    *out = nullptr;
  }
  return Status::NotSupported;
}

}  // namespace media
}  // namespace nycdesk
