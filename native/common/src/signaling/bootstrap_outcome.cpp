#include "nycdesk/signaling/bootstrap_outcome.hpp"

#include <cstddef>

namespace nycdesk {
namespace signaling {
namespace {

bool IsHex64(std::string_view text) {
  if (text.size() != 64) {
    return false;
  }
  for (const char ch : text) {
    const bool digit = ch >= '0' && ch <= '9';
    const bool lower = ch >= 'a' && ch <= 'f';
    const bool upper = ch >= 'A' && ch <= 'F';
    if (!digit && !lower && !upper) {
      return false;
    }
  }
  return true;
}

// 服务端错误码 → 分类。只认**这一跳**会出现的码：把别的阶段的码也收进来，
// 会让"服务器回了什么"与"这次卡在哪"两件事糊在一起。
SignalingFailure ClassifyServerCode(BootstrapStage stage, std::string_view code) {
  if (code.empty()) {
    return SignalingFailure::kNone;
  }
  if (code == "RATE_LIMITED") {
    return SignalingFailure::kRateLimited;
  }
  switch (stage) {
    case BootstrapStage::kLookup:
      if (code == "PAIR_CODE_INVALID" || code == "PAIR_CODE_EXPIRED") {
        return SignalingFailure::kPairCodeRejected;
      }
      break;
    case BootstrapStage::kConnect:
      if (code == "AUTH_FAILED" || code == "IDENTITY_CHANGED" || code == "ROLE_CONFLICT") {
        return SignalingFailure::kIdentityRejected;
      }
      break;
    case BootstrapStage::kRelay:
      if (code == "RELAY_REQUIRED" || code == "RELAY_UNAVAILABLE" || code == "RELAY_REJECTED" ||
          code == "RELAY_GRANT_EXPIRED") {
        return SignalingFailure::kRelayUnavailable;
      }
      break;
    case BootstrapStage::kDial:
    case BootstrapStage::kCandidate:
    case BootstrapStage::kRegister:
    case BootstrapStage::kNone:
      break;
  }
  return SignalingFailure::kNone;
}

}  // namespace

SignalingFailure ClassifySignalingFailure(BootstrapStage stage, Status status,
                                          std::string_view server_code) {
  if (IsOk(status)) {
    return SignalingFailure::kNone;
  }
  if (status == Status::InvalidArgument) {
    return SignalingFailure::kInvalidArguments;
  }
  // 服务端明确说过原因时以它为准：那是线上拿到的，比本地 Status 更具体。
  const SignalingFailure from_code = ClassifyServerCode(stage, server_code);
  if (from_code != SignalingFailure::kNone) {
    return from_code;
  }
  switch (stage) {
    case BootstrapStage::kDial:
      // 这三条是**身份**结论，不是网络结论：重连不会变对，文案必须指向配置。
      if (status == Status::PinMismatch) {
        return SignalingFailure::kServerPinMismatch;
      }
      if (status == Status::ChainIncomplete) {
        return SignalingFailure::kServerChainIncomplete;
      }
      if (status == Status::Timeout) {
        return SignalingFailure::kTimeout;
      }
      return SignalingFailure::kServerUnreachable;
    case BootstrapStage::kLookup:
      // lookup 阶段链路断了 = 服务器没了，不是"码不对"：把 IoError 说成码错会让用户
      // 去要一张新码，而真正要修的是服务器。
      if (status == Status::Timeout) {
        return SignalingFailure::kTimeout;
      }
      return SignalingFailure::kServerUnreachable;
    case BootstrapStage::kCandidate:
      if (status == Status::NotFound) {
        return SignalingFailure::kDeviceNotRegistered;
      }
      if (status == Status::Timeout) {
        return SignalingFailure::kTimeout;
      }
      return SignalingFailure::kPeerUnreachable;
    case BootstrapStage::kRegister:
      // 登记失败不致命（会话仍可走"不带 pub_key"的老路径），所以它不该被报成失败。
      return SignalingFailure::kNone;
    case BootstrapStage::kConnect:
      if (status == Status::Timeout) {
        return SignalingFailure::kTimeout;
      }
      return SignalingFailure::kInternal;
    case BootstrapStage::kRelay:
      if (status == Status::Timeout) {
        return SignalingFailure::kTimeout;
      }
      return SignalingFailure::kRelayUnavailable;
    case BootstrapStage::kNone:
      break;
  }
  return SignalingFailure::kInternal;
}

const char* SignalingFailureText(SignalingFailure failure) noexcept {
  switch (failure) {
    case SignalingFailure::kNone:
      return "";
    case SignalingFailure::kInvalidArguments:
      return "参数不完整：服务器地址、配对码、服务器 pin 都必须填，pin 是 64 位十六进制";
    case SignalingFailure::kServerUnreachable:
      return "连不上信令服务器：地址或端口不对，或服务器没在运行";
    case SignalingFailure::kServerPinMismatch:
      return "信令服务器证书与配置的 pin 不匹配：换了服务器或证书就要换 pin；已拒绝连接（不会退回不校验）";
    case SignalingFailure::kServerChainIncomplete:
      return "信令服务器没有随证书发中间 CA，无法按 pin 校验它的身份；已拒绝连接";
    case SignalingFailure::kPairCodeRejected:
      return "配对码不对或已失效（被控端重启后码会变，也可能是那台被控端已不在服务器上）：请向被控端要当前的码";
    case SignalingFailure::kRateLimited:
      return "配对码尝试次数过多，服务器暂时拒绝：请过一会儿再试";
    case SignalingFailure::kDeviceNotRegistered:
      return "配对码有效，但被控端没有向这台服务器上报可用地址（可能刚下线）：请确认它还在运行";
    case SignalingFailure::kPeerUnreachable:
      return "找到了被控端，但它的地址都连不上：可能不在同一网络，而这台服务器没有中继";
    case SignalingFailure::kTimeout:
      return "信令服务器在预算时间内没有回应：请检查网络，或稍后重试";
    case SignalingFailure::kRelayUnavailable:
      return "服务器没有可用的中继，而直连又不可达：请在能直连被控端的网络里重试";
    case SignalingFailure::kIdentityRejected:
      return "服务器拒绝了本次会话的身份（IDENTITY_CHANGED）：让被控端重新启动取一张新码再连";
    case SignalingFailure::kInternal:
      return "信令解析失败：服务器返回了未预期的错误";
  }
  return "信令解析失败";
}

bool ValidateSignalingArguments(std::string_view host, std::uint16_t port, std::string_view pair_code,
                                std::string_view server_pin_sha256_hex, SignalingFailure* why) {
  if (why != nullptr) {
    *why = SignalingFailure::kInvalidArguments;
  }
  if (host.empty() || host.size() >= 64) {
    return false;
  }
  // 地址只收 host（端口是独立参数）：把 "host:port" 塞进 host 会被 getaddrinfo 当成主机名，
  // 报出来的错会是"名字解析失败"，与真正的问题（填错了字段）隔了一层。
  if (host.find(':') != std::string_view::npos) {
    return false;
  }
  if (port == 0) {
    return false;
  }
  if (pair_code.empty()) {
    return false;
  }
  if (!IsHex64(server_pin_sha256_hex)) {
    return false;
  }
  if (why != nullptr) {
    *why = SignalingFailure::kNone;
  }
  return true;
}

bool AdvisoryConnectMayContinue(bool advisory_connect, bool identity_changed) {
  return advisory_connect && !identity_changed;
}

}  // namespace signaling
}  // namespace nycdesk
