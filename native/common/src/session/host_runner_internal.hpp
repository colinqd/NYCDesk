// host_runner 内部共享声明：会话接入（直连/中继/打洞）、启动闸门与横幅、编码器配置。
//
// 为什么单独一个头：这些是 host_runner.cpp 拆出的几个 TU（host_session_acquire.cpp /
// host_serve.cpp / host_watchdog.cpp / host_video_pipeline.cpp）之间的内部契约，不属于
// nycdesk_common 的公开接口。放 src/session/ 下，只有同目录的 .cpp 会 include 它。

#ifndef NYCDESK_SESSION_HOST_RUNNER_INTERNAL_HPP_
#define NYCDESK_SESSION_HOST_RUNNER_INTERNAL_HPP_

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/log/event.hpp"
#include "nycdesk/media/audio_encoder.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/link_info.hpp"
#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace session {

// 编码器生命周期：Shutdown 必须显式调用（MF 的 MFT 要释放），而 unique_ptr 只析构。
struct VideoEncoderOwner {
  media::VideoEncoder* encoder{nullptr};
  VideoEncoderOwner() = default;
  VideoEncoderOwner(const VideoEncoderOwner&) = delete;
  VideoEncoderOwner& operator=(const VideoEncoderOwner&) = delete;
  ~VideoEncoderOwner() {
    if (encoder != nullptr) {
      encoder->Shutdown();
      delete encoder;
    }
  }
};

// 音频编码器的生命周期：与 VideoEncoderOwner 同一条理由（MF 的 MFT 要显式释放）。
struct AudioEncoderOwner {
  media::AudioEncoder* encoder{nullptr};
  AudioEncoderOwner() = default;
  AudioEncoderOwner(const AudioEncoderOwner&) = delete;
  AudioEncoderOwner& operator=(const AudioEncoderOwner&) = delete;
  ~AudioEncoderOwner() {
    if (encoder != nullptr) {
      encoder->Shutdown();
      delete encoder;
    }
  }
};

inline std::uint64_t NowMs(Clock& clock) { return clock.NowUs() / 1000u; }

// 日志字段只关心"第几毫秒"。刻意分两步写：一行式的 duration_cast 嵌套到处都是，
// 读的人很难看出量的是哪个区间（这里量的是"从这一条腿开始到现在"）。
inline std::uint64_t SinceMs(std::chrono::steady_clock::time_point began) {
  const auto span = std::chrono::steady_clock::now() - began;
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(span).count());
}

// 启动行只打印级别名：common 的 CaptureLevelName 在 capture_ladder.cpp，
// 而 win_media 的 nycdesk_common 只挑需要的典型源文件，这里用局部映射避免多引一个 TU。
inline const char* CaptureLevelLabel(CaptureLevel level) noexcept {
  // 顺序必须与 CaptureLevel 的枚举值一一对应。少了 lock_screen 那一档时，锁屏共享期间
  // 的 `capture_black enter level=unknown` 会让人以为「后端没报级别」，而实际是锁屏源
  // （2026-12-21 现场就是这么被误读的）。
  static const char* const kNames[] = {"wgc", "dxgi", "wgc_window", "gdi", "x11_shm",
                                       "lock_screen"};
  const std::uint32_t index = static_cast<std::uint32_t>(level);
  return index < (sizeof(kNames) / sizeof(kNames[0])) ? kNames[index] : "unknown";
}

// 会话循环卡死时的退出码（COL-242）。与 0（正常收工）、1（启动/运行失败）、
// 3（本机已有另一个宿主、壳改走接管判定）都不同：壳读到它就按"异常退出"自愈重启，
// 而重启沿用同一个配对码（ControlledRestartPolicy），远端不需要换码。
inline constexpr int kHostStalledExitCode = 70;

// 中继那条腿这一步走到哪了。**枚举而不是裸字符串**：这七种结局会原样进 `session_race`
// 日志、进现场排障脚本、也进报告里「两条腿真的并发了吗」的判据 —— 少一个值、或者拼错
// 一个值，都只会在别人 grep 日志的时候才被发现。
//
// 为什么 `rejected` 必须与 `pair_timeout` 分开（NYCD-252 B5 的后续）：中继明确回
// `ERR replay/superseded/expired` 说明**这张票死了**，换票才有救；`pair_timeout` 是
// 「票是好的，对端没来」。两者在界面上该给不同的建议，日志里也必须能一眼分开
// —— 旧实现把它们都写成 pair_timeout，用户与管理员因此都会走错下一步。
enum class RelayLegState : std::uint8_t {
  Off = 0,          // 本次会话没配中继（config.relay_grant 为空）
  None = 1,         // 配了中继，但这一拍还取不到票（或信令在重连）：正常空轮询
  Granted = 2,      // 票到手了（还没拨，或正在拨）
  Failed = 3,       // 取票失败 / 拨号失败 / 前导失败（TLS 那一跳另算）：可重试的链路问题
  PairTimeout = 4,  // 票是好的，对端没在中继上出现
  Rejected = 5,     // 中继明确拒了这张票（replay / superseded / expired / bad_token …）
  Ok = 6,           // 配上对了，这条腿赢了
};

const char* RelayLegName(RelayLegState state);

struct LegFacts {
  std::string punch{"off"};  // off | ok | failed | idle | abandoned
  std::uint64_t punch_ms{0};
  RelayLegState relay{RelayLegState::Off};
  std::uint64_t grant_ms{0};  // 从开始等会话到票到手
  std::uint64_t dial_ms{0};   // 从票到手到会话 TLS 完成
  std::uint64_t elapsed_ms{0};
  // 2026-12-12：把 20 秒的空白拆到具体调用上。现场 pid 32004 的第一次等待自报
  // elapsed_ms=20347，而直接 accept / 中继取票 / 拨号 / TLS 各自花了多少一行都没有。
  std::uint64_t direct_ms{0};  // listener.Accept 累计（正常情况下每拍 200ms 空轮询）
  std::uint64_t tls_ms{0};     // 会话 TLS 握手累计（直连/中继/打洞三条腿）
};

// 等一条会话连接：直连监听、中继票、UDP 打洞**三条**同时武装，先到先得。
// 返回 Ok 且 *out == nullptr = 收到停止请求。
Status AcquireSessionSocket(const HostConfig& config, transport::Listener& listener,
                            log::EventSink& event_sink, std::unique_ptr<transport::Socket>* out,
                            LinkKind* kind, LinkFacts* facts, LegFacts* legs);

// 启动前的认证闸门：RunHost 与长驻循环共用一份判据。
Status ValidateHostStart(const HostConfig& config);

// 监听横幅（`port=` / `link_armed` / `lan_addr`）。
void PrintListenBanner(const HostConfig& config, const transport::Listener& listener);

media::EncoderConfig MakeHostEncoderConfig(const HostConfig& config, int width, int height);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_HOST_RUNNER_INTERNAL_HPP_
