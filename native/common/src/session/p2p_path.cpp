// 会话路径选择（UDP 这一级）的唯一实现。

#include "nycdesk/session/p2p_path.hpp"

#include <utility>

namespace nycdesk {
namespace session {
namespace {

void Emit(const std::function<void(std::string_view)>& log, const std::string& line) {
  if (log) {
    log(line);
  }
}

}  // namespace

UdpPathResult OpenUdpPath(UdpPathRequest request, Clock& clock,
                          const std::function<void(std::string_view)>& log) {
  UdpPathResult result;
  if (request.socket == nullptr) {
    result.failure = PathFailure::kSocketUnavailable;
    result.fallback_required = true;
    result.reason = "UDP 打洞不可用：本端开不出 UDP socket（平台不支持或端口被占）→ 走下一级";
    Emit(log, "p2p_path=udp_unavailable reason=socket_unavailable");
    return result;
  }
  auto puncher = transport::MakeUdpPuncher(std::move(request.socket), request.peer, request.ticket,
                                           request.punch, clock);
  if (puncher == nullptr) {
    result.failure = PathFailure::kSocketUnavailable;
    result.fallback_required = true;
    result.reason = "UDP 打洞不可用：打洞器初始化失败 → 走下一级";
    Emit(log, "p2p_path=udp_unavailable reason=init_failed");
    return result;
  }

  const transport::PunchState state = transport::RunPunch(puncher.get(), clock);
  result.stats = puncher->stats();
  if (state == transport::PunchState::kPunched) {
    result.punched = true;
    result.stream = puncher->TakeStream(request.stream);
    result.reason = puncher->reason();
    Emit(log, "p2p_path=udp_punched " + result.reason);
    return result;
  }

  result.failure = PathFailure::kPunchFailed;
  result.punch_failure = puncher->failure();
  result.fallback_required = true;
  // 原因里必须同时有「打洞这一级为什么失败」与「下一步去哪」：
  // 只有前者，用户看到的是"连不上"；只有后者，排障的人不知道为什么。
  result.reason = puncher->reason() + " → 走下一级（中继/直连）";
  Emit(log, "p2p_path=udp_failed failure=" + std::string(transport::PunchFailureText(puncher->failure())) +
                " reason=" + result.reason);
  return result;
}

Status DialSessionOverPunchedUdp(std::unique_ptr<transport::Socket> stream,
                                 const transport::SessionTlsConfig& tls,
                                 std::uint32_t handshake_timeout_ms, transport::Socket** out,
                                 transport::SessionTlsInfo* info) {
  if (stream == nullptr || out == nullptr) {
    return Status::InvalidArgument;
  }
  // 走的仍是 session_tls 那一份：pin 校验、版本协商、失败路径的 observed pin 全都不变。
  // SNI 传空：会话通道的宿主身份是自签证书，判据永远是 pin（见 session_tls.hpp）。
  return transport::DialSessionOver(std::move(stream), tls, "", handshake_timeout_ms, out, info);
}

}  // namespace session
}  // namespace nycdesk
