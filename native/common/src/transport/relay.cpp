// DialRelay：拨中继 + 票据前导握手。
//
// 这一段是"谁先说话"的差别所在：TCP 建起来之后，先发四行控制面，等到 PAIRED 才算
// 这条流可用。之后它跟一条普通直连 TCP 没有任何区别 —— 会话 TLS 在它之上端到端完成。
//
// 失败处置：中继的 ERR 行带的是**枚举原因**（bad_token / expired / replay / role_taken …），
// 这里原样带回给调用方并打一行 `relay_prelude=failed reason=<code>`。不把原因映射成
// Status 枚举：Status 只有一个笼统的 IoError，把它们压成同一个值会让"票过期"和"网络不通"
// 在日志里无法区分 —— 而这两件事的处置完全相反（重新申请 vs 检查网络）。

#include "nycdesk/transport/relay.hpp"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/session_tls.hpp"

namespace nycdesk {
namespace transport {
namespace {

constexpr std::uint32_t kPreludePollMs = 250;
constexpr int kPreludeMaxLines = 4;

// 读一行（不含换行符）。带超时语义：Timeout 是"还没到"，IoError 才是断链。
Status ReadLine(Socket& socket, std::string* line) {
  line->clear();
  char chunk[256];
  for (;;) {
    const std::size_t newline = line->find('\n');
    if (newline != std::string::npos) {
      line->resize(newline);
      if (!line->empty() && line->back() == '\r') {
        line->pop_back();
      }
      return Status::Ok;
    }
    if (line->size() > 4096u) {
      // 中继的应答行最长也就几十字节；长过这个数说明对面不是中继。
      return Status::Internal;
    }
    std::size_t got = 0;
    const Status status = socket.Recv(chunk, sizeof(chunk), &got);
    if (status == Status::Timeout) {
      return Status::Timeout;
    }
    if (!IsOk(status)) {
      return status;
    }
    line->append(chunk, got);
  }
}

}  // namespace

Status DialRelay(const RelayEndpoint& endpoint, Socket** out, std::string* error_reason) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (!endpoint.configured() || endpoint.token.empty() || endpoint.session_id.empty() || endpoint.role.empty()) {
    return Status::InvalidArgument;
  }

  Socket* raw = nullptr;
  Endpoint target{};
  const std::size_t host_length = std::string_view(endpoint.host).size();
  const std::size_t copy_length = host_length < sizeof(target.host) - 1 ? host_length : sizeof(target.host) - 1;
  std::memcpy(target.host, endpoint.host, copy_length);
  target.host[copy_length] = '\0';
  target.port = endpoint.port;

  const std::uint32_t timeout_ms = endpoint.timeout_ms == 0 ? 5000u : endpoint.timeout_ms;
  const Status dialed = Dial(target, timeout_ms, &raw);
  if (!IsOk(dialed) || raw == nullptr) {
    std::printf("relay_dial=failed phase=tcp peer=%s:%u\n", endpoint.host, static_cast<unsigned>(endpoint.port));
    std::fflush(stdout);
    return IsOk(dialed) ? Status::IoError : dialed;
  }
  std::unique_ptr<Socket> socket(raw);
  (void)socket->SetTimeout(kPreludePollMs, timeout_ms);
  (void)socket->SetNoDelay(true);

  const std::string prelude = FormatRelayPrelude(endpoint);
  const Status wrote = socket->Send(MakeSpan(reinterpret_cast<const std::uint8_t*>(prelude.data()), prelude.size()));
  if (!IsOk(wrote)) {
    socket->Close();
    std::printf("relay_dial=failed phase=write\n");
    std::fflush(stdout);
    return wrote;
  }

  bool paired = false;
  bool authenticated = false;
  // 总预算 = 单次轮询超时 × 轮数。用轮数而不是绝对 deadline，是因为 Socket 只暴露
  // 相对超时；轮数按 timeout_ms 换算，语义等价且不需要在 common 里读时钟。
  const int max_polls = static_cast<int>(timeout_ms / kPreludePollMs) + 8;
  for (int polls = 0; polls < max_polls && !paired; ++polls) {
    std::string line;
    const Status read = ReadLine(*socket, &line);
    if (read == Status::Timeout) {
      continue;
    }
    if (!IsOk(read)) {
      socket->Close();
      std::printf("relay_dial=failed phase=read status=%s\n", StatusName(read));
      std::fflush(stdout);
      return read;
    }
    const RelayReply reply = ParseRelayReply(line);
    switch (reply.kind) {
      case RelayReplyKind::Ok:
        authenticated = true;
        break;
      case RelayReplyKind::Paired:
        paired = true;
        break;
      case RelayReplyKind::Error:
        socket->Close();
        if (error_reason != nullptr) {
          *error_reason = reply.detail;
        }
        std::printf("relay_prelude=failed reason=%s role=%s\n", reply.detail.c_str(), endpoint.role.c_str());
        std::fflush(stdout);
        return Status::IoError;
      case RelayReplyKind::Unknown:
        // 不认识的行直接丢弃并继续读：中继可能在某次升级里多发一行说明，
        // 但"看不懂就失败"会让小幅演进变成硬中断。
        break;
    }
  }

  if (!paired || !authenticated) {
    socket->Close();
    if (error_reason != nullptr) {
      *error_reason = "pair_timeout";
    }
    std::printf("relay_prelude=failed reason=pair_timeout role=%s\n", endpoint.role.c_str());
    std::fflush(stdout);
    return Status::Timeout;
  }

  (void)socket->SetTimeout(5000, 30000);
  std::printf("relay_prelude=pairing_done role=%s session=%s peer=%s:%u\n", endpoint.role.c_str(),
              endpoint.session_id.c_str(), endpoint.host, static_cast<unsigned>(endpoint.port));
  // 票据内容不进日志：它是一次性凭据，写进日志等于把"再连一次"的能力留在磁盘上。
  std::fflush(stdout);
  *out = socket.release();
  return Status::Ok;
}

Status DialSessionOrRelay(const Endpoint& endpoint, const RelayEndpoint& relay, const SessionTlsConfig& tls,
                         std::uint32_t timeout_ms, Socket** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (!relay.configured()) {
    return DialSession(endpoint, tls, timeout_ms, out);
  }
  Socket* raw = nullptr;
  std::string reason;
  const Status relayed = DialRelay(relay, &raw, &reason);
  if (!IsOk(relayed) || raw == nullptr) {
    return IsOk(relayed) ? Status::IoError : relayed;
  }
  // SNI 用宿主登记的地址名；中继路径下 pin 才是身份判据，SNI 只影响握手报文的内容。
  const char* const target_name = endpoint.host[0] != '\0' ? endpoint.host : "nycdesk-relay";
  return DialSessionOver(std::unique_ptr<Socket>(raw), tls, target_name, timeout_ms, out);
}

}  // namespace transport
}  // namespace nycdesk
