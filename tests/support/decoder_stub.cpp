// 客户端链路在 MinGW 测试可执行文件里的解码器出口替身（只给测试用）。
//
// 为什么必须有它：`RunClient` 与 `RunVideoClient` 编在同一个 TU（client_runner.cpp），
// 所以只要链接了 RunClient，`CreateVideoDecoder` 就必须有定义 —— 而平台解码器
// （win_media/decoder_mf.cpp、linux_media/decoder_openh264.cpp）不进 MinGW 的 common 构建。
//
// 为什么替身是"如实说不支持"而不是假装能用：用到它的用例走的是**明文回声**，这个出口
// 一次都不会被调用。替成 NotSupported 之后，真有人在这个目标上启用视频接收会当场看到
// 明确的失败，而不是"链不上"或者更糟的"假装解出来了"。与 tls_stub.cpp 同一条口径。

#include "nycdesk/media/decoder.hpp"

namespace nycdesk {
namespace media {

Status CreateVideoDecoder(const DecoderConfig& /*config*/, VideoDecoder** out) {
  if (out != nullptr) {
    *out = nullptr;
  }
  return Status::NotSupported;
}

}  // namespace media
}  // namespace nycdesk
