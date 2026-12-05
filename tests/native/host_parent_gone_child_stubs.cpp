// `RunHost` 在 MinGW 工程里需要的三个**平台出口**的替身（只给 host_parent_gone_child 用）。
//
// 为什么需要：RunHost 是产品会话层，它会引用平台层提供的那几个工厂/建链函数 ——
//   * `CreateTlsProvider` / `DialTls`：TLS 实现在平台工程里（Windows = Schannel 在 win_media，
//     Linux = OpenSSL 在 linux_media）；
//   * `CreateVideoEncoder`：编码器同样是平台实现（MF / OpenH264）。
// 而 MinGW 那套 CMake 只有 common + 单测（`native/CMakeLists.txt` 的说明：平台层不进入本构建），
// 于是"把 RunHost 编进一个 MinGW 可执行文件"必然缺这三个符号。`nycdesk_peer` 至今默认 OFF
// 也是同一个原因。
//
// 为什么替身是"如实说不支持"而不是假装能用：这条验收走的是**明文会话 + 无视频**，
// 三个出口一次都不会被调用。替成 `NotSupported`/空指针之后，真有人在这个目标上启用
// TLS 或视频，会当场看到明确的失败，而不是"链不上"或者更糟的"静默按明文/无编码跑"。
//
// TLS 那两个替身已抽到 `tests/support/tls_stub.hpp`：viewport_ack_truth 也需要同一份，
// 而两份逐字节相同的定义会被 dup 门禁算成新增重复（2026-12-02 实测 +172 token）。
// 本文件只剩编码器这一个出口 —— 它是**本目标独有**的语义（无视频），不该被共享。
// 这也是本文件**只**编进 MinGW 目标的原因：MSVC 侧由 nycdesk_win_media 提供真实现，
// 两份同时存在就是重复定义（所以它单独成一个源文件，而不是靠宏塞进 child 的 TU 里）。

#include <cstdint>
#include <string>
#include <string_view>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/audio_encoder.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls.hpp"
#include "nycdesk/transport/tls_provider.hpp"
#include "tls_stub.hpp"

namespace nycdesk {
namespace media {

Status CreateVideoEncoder(const EncoderConfig& /*config*/, VideoEncoder** out) {
  if (out != nullptr) {
    *out = nullptr;
  }
  return Status::NotSupported;
}

// 麦克风（schema_rev 24）：本可执行文件不跑音频，如实说"本平台没有"。
// 不给它一个定义会让 RunHost 的引用变成链接期的 undefined reference。
Status CreateAudioEncoder(const AudioEncoderConfig& /*config*/, AudioEncoder** out) {
  if (out != nullptr) {
    *out = nullptr;
  }
  return Status::NotSupported;
}

}  // namespace media
}  // namespace nycdesk
