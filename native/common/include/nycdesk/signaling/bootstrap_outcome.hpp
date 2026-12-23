// 「经信令服务器连被控端」失败在哪一跳、该对用户怎么说 —— 唯一一份判据。
//
// 为什么单独成层：桌面主控（FFI）与 CLI 都要回答同一件事，而答案必须能照做。
// 同一个故障写两遍的后果是 CLI 日志里是 `PAIR_CODE_INVALID`、界面上是「连接失败」，
// 这两句话指向的排查方向完全不同（要新码 vs 查网络）。
//
// 纯函数、无 IO、无平台头：所以它能进 MinGW 的单测。真正的建连在
// `session_bootstrap.cpp`（依赖平台 TLS，只进平台工程）。
//
// 一条事实必须如实写在这里而不是藏进文案：**服务端不区分「码错」与「码对应的设备已不在」**
// （registry.Lookup 对两者都回 PAIR_CODE_INVALID，见 server/signaling/internal/registry/
// registry.go 的 deviceForCodeLocked）。所以 kPairCodeRejected 的文案必须同时覆盖两种可能，
// 不能替用户断言"码打错了"。

#ifndef NYCDESK_SIGNALING_BOOTSTRAP_OUTCOME_HPP_
#define NYCDESK_SIGNALING_BOOTSTRAP_OUTCOME_HPP_

#include <cstdint>
#include <string_view>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace signaling {

// 解析走到哪一跳。阶段与 Status 必须分开：同一个 Status::Timeout 在 kDial 是
// 「服务器不可达」、在 kLookup 是「服务器没回话」，前者要查地址，后者要查服务器。
enum class BootstrapStage : std::uint8_t {
  kNone = 0,
  kDial,       // 连信令服务器（TLS 1.3 + CA pin）
  kLookup,     // 配对码 → 被控端与候选地址
  kCandidate,  // 候选选择 / 竞速
  kRegister,   // 主控端身份登记（失败不致命，见 session_bootstrap.cpp）
  kConnect,    // 会话登记（服务器记下"这次选了哪台"）
  kRelay,      // 中继授权
};

// 面向用户的失败分类。每一种对应一句**能照做**的话（SignalingFailureText）。
enum class SignalingFailure : std::uint8_t {
  kNone = 0,
  kInvalidArguments,       // 本端参数不成立：地址/端口/码/pin 缺或形状不对
  kServerUnreachable,      // TCP/TLS 没连上（地址错、服务器没跑、被防火墙拦）
  kServerPinMismatch,      // 服务端证书与 pin 不符（换了服务器/证书，或 pin 抄错）
  kServerChainIncomplete,  // 服务端没随叶子发中间 CA：按 CA pin 校验无从谈起
  kPairCodeRejected,       // 码错，或码对应的被控端已不在服务器上（服务端不区分）
  kRateLimited,            // 尝试次数过多（单码或单 IP 节流）
  kDeviceNotRegistered,    // lookup 成功但没有任何可用地址（被控端刚下线）
  kPeerUnreachable,        // 找到了被控端，但候选地址都连不上
  kTimeout,                // 服务器没在预算内回话
  kRelayUnavailable,       // 服务器没有中继，而直连不可达
  kIdentityRejected,       // 服务器拒绝了本次会话的身份（IDENTITY_CHANGED 一类）
  kInternal,               // 服务器回了未预期的错误
};

// 服务端错误码是线上值（protocol/schema/errors.toml 的生成物），这里只做分类，
// 不复制常量表：传进来的是 `SignalingError::code` 原文。
SignalingFailure ClassifySignalingFailure(BootstrapStage stage, Status status,
                                          std::string_view server_code);

// 一句面向用户的话（中文，含下一步动作）。未知分类返回一句诚实的兜底。
const char* SignalingFailureText(SignalingFailure failure) noexcept;

// 本端参数是否成立。不成立时 why 给出分类（kInvalidArguments 或更具体的形状问题）。
//
// 为什么 pin 必须在这里就判 64 位 hex：把错形状的 pin 交给 TLS 层，用户看到的是
// 「证书不匹配」——那会把人引去查服务器证书，而真正要改的是本端配置。
bool ValidateSignalingArguments(std::string_view host, std::uint16_t port, std::string_view pair_code,
                                std::string_view server_pin_sha256_hex, SignalingFailure* why);

// connect 被拒后是否允许按 advisory 继续直连。
//
// 身份类拒绝（AUTH_FAILED / IDENTITY_CHANGED）必须短路：advisory 的语义只是
// 「connect 只是这次选了哪台的登记，失败不挡直连」，不能把「服务端拒绝了你的身份」
// 洗成成功继续连（CREW：安全错误不许被重试/降级路径洗掉）。
bool AdvisoryConnectMayContinue(bool advisory_connect, bool identity_changed);

}  // namespace signaling
}  // namespace nycdesk

#endif  // NYCDESK_SIGNALING_BOOTSTRAP_OUTCOME_HPP_
