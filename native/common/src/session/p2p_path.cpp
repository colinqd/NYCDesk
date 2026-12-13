// 会话路径选择（UDP 这一级）的唯一实现；设计取舍见 p2p_path.hpp，这里只落动作。

#include "nycdesk/session/p2p_path.hpp"

#include <utility>

namespace nycdesk {
namespace session {
UdpPathResult OpenUdpPath(UdpPathRequest request, Clock& clock,
                          const std::function<void(std::string_view)>& log) {
  UdpPathResult result;
  if (request.socket == nullptr) {
    result.failure = PathFailure::kSocketUnavailable;
    result.fallback_required = true;
    result.reason = "UDP 打洞不可用：本端开不出 UDP socket（平台不支持或端口被占）→ 走下一级";
    EmitPathLog(log, "p2p_path=udp_unavailable reason=socket_unavailable");
    return result;
  }
  auto puncher = transport::MakeUdpPuncher(std::move(request.socket), request.peer, request.ticket,
                                           request.punch, clock);
  if (puncher == nullptr) {
    result.failure = PathFailure::kSocketUnavailable;
    result.fallback_required = true;
    result.reason = "UDP 打洞不可用：打洞器初始化失败 → 走下一级";
    EmitPathLog(log, "p2p_path=udp_unavailable reason=init_failed");
    return result;
  }

  const transport::PunchState state =
      transport::RunPunch(puncher.get(), clock, 4096, request.cancel);
  result.stats = puncher->stats();
  // 取消优先于"打洞成功"：这一刻中继那条腿已经把会话接走了，一条晚到的 UDP 流
  // 只会让已出画面的会话抖一次（默认不切换，见 host_runner.cpp 的仲裁注释）。
  if (request.cancel != nullptr && request.cancel->load()) {
    result.cancelled = true;
    result.reason = "打洞已取消（另一条腿先成），本端不再等待";
    EmitPathLog(log, "p2p_path=udp_cancelled reason=race_lost");
    return result;
  }
  if (state == transport::PunchState::kPunched) {
    result.punched = true;
    result.stream = puncher->TakeStream(request.stream);
    result.reason = puncher->reason();
    EmitPathLog(log, "p2p_path=udp_punched " + result.reason);
    return result;
  }

  result.failure = PathFailure::kPunchFailed;
  result.punch_failure = puncher->failure();
  result.fallback_required = true;
  result.reason = puncher->reason() + kNextLevelSuffix;
  EmitPathLog(log, "p2p_path=udp_failed failure=" + std::string(transport::PunchFailureText(puncher->failure())) +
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
  return transport::DialSessionOver(std::move(stream), tls, "", "udp", handshake_timeout_ms, out,
                                    info);
}

Status AcceptSessionOverPunchedUdp(std::unique_ptr<transport::Socket> stream,
                                   transport::TlsServerIdentity* identity,
                                   std::uint32_t handshake_timeout_ms,
                                   std::unique_ptr<transport::Socket>* out,
                                   transport::SessionTlsInfo* info) {
  if (stream == nullptr || out == nullptr) {
    return Status::InvalidArgument;
  }
  // 与直连/中继两条路落在同一个 AcceptSession 上：错 pin 仍在这里被拒，reason 仍是 pinned 那句。
  return transport::AcceptSession(std::move(stream), identity, handshake_timeout_ms, out, info);
}

}  // namespace session
}  // namespace nycdesk
