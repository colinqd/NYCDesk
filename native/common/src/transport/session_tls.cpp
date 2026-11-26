// 会话通道 TLS 建链的实现（客户端 Dial / 服务端 Accept）。
//
// 这一层只做三件事：把"用不用 TLS"变成一次显式判断、把 pin 校验交给握手、把结果打成
// `session_tls=` 一行。协议、媒体、输入一概不碰 —— 它们看到的是一个已完成握手的 Socket。

#include "nycdesk/transport/session_tls.hpp"

#include <cstdio>
#include <utility>

#include "nycdesk/transport/tls.hpp"

namespace nycdesk {
namespace transport {
namespace {

bool IsHexPin(std::string_view text) {
  if (text.size() != 64) {
    return false;
  }
  for (const char c : text) {
    const bool digit = c >= '0' && c <= '9';
    const bool lower = c >= 'a' && c <= 'f';
    const bool upper = c >= 'A' && c <= 'F';
    if (!digit && !lower && !upper) {
      return false;
    }
  }
  return true;
}

// 明文通道的告警只有一处：两端都用这句，日志里 grep `session_tls=off` 就知道是明文会话。
void WarnPlaintext(const char* role) {
  std::printf("session_tls=off role=%s\n", role);
  std::fflush(stdout);
  std::fprintf(stderr, "warning: %s 会话通道为**明文 TCP**（媒体与输入不加密）；仅限开发/回环\n", role);
}

}  // namespace

std::string_view SessionTlsConfigError(const SessionTlsConfig& config) {
  if (!config.enabled) {
    return {};  // 明文是显式选择，不在这里拦
  }
  if (config.peer_spki_pin_sha256_hex.empty()) {
    return "TLS 已开启但没有对端 SPKI pin（--peer-tls-pin 64 位 hex；明文请显式 --insecure-plaintext）";
  }
  if (!IsHexPin(config.peer_spki_pin_sha256_hex)) {
    return "对端 SPKI pin 必须是 64 位十六进制（SPKI DER 的 SHA-256）";
  }
  return {};
}

Status DialSession(const Endpoint& endpoint, const SessionTlsConfig& tls, std::uint32_t connect_timeout_ms,
                   Socket** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (!SessionTlsConfigError(tls).empty()) {
    return Status::InvalidArgument;
  }
  if (!tls.enabled) {
    const Status dialed = Dial(endpoint, connect_timeout_ms, out);
    if (IsOk(dialed)) {
      WarnPlaintext("client");
    }
    return dialed;
  }
  std::string negotiated;
  const Status dialed =
      // 会话身份是**自签叶子**（进程内一次性证书或运维部署的 PFX），没有中间 CA 可钉，
      // 因此这里显式保持 kLeaf——与信令那条路的 kIssuerCA 是两种口径，不能混用。
      DialTls(endpoint, tls.peer_spki_pin_sha256_hex, connect_timeout_ms, out, &negotiated,
              PeerPinSubject::kLeaf);
  if (!IsOk(dialed)) {
    // 具体原因（TLS_PIN_MISMATCH / 协商版本不符 / 读记录失败）由 TLS 实现打在 stderr，
    // 这里只补一条带结论的行，脚本与人都能直接判读"没连上的是哪一段"。
    std::printf("session_tls=failed role=client peer=%s:%u\n", endpoint.host,
                static_cast<unsigned>(endpoint.port));
    std::fflush(stdout);
    return dialed;
  }
  TlsSocket* socket = dynamic_cast<TlsSocket*>(*out);
  const std::string_view peer_pin = socket == nullptr ? std::string_view() : socket->peer_pin();
  std::printf("session_tls=%s role=client peer=%s:%u peer_pin=%.*s\n", negotiated.c_str(), endpoint.host,
              static_cast<unsigned>(endpoint.port), static_cast<int>(peer_pin.size()), peer_pin.data());
  std::fflush(stdout);
  return Status::Ok;
}

Status AcceptSession(std::unique_ptr<Socket> tcp, TlsServerIdentity* identity,
                     std::uint32_t handshake_timeout_ms, std::unique_ptr<Socket>* out,
                     SessionTlsInfo* info) {
  if (tcp == nullptr || out == nullptr) {
    return Status::InvalidArgument;
  }
  out->reset();
  if (identity == nullptr) {
    WarnPlaintext("host");
    *out = std::move(tcp);
    return Status::Ok;
  }
  TlsServerProvider* raw_provider = nullptr;
  const Status made = identity->MakeProvider(&raw_provider);
  if (!IsOk(made) || raw_provider == nullptr) {
    std::fprintf(stderr, "tls: 服务端 provider 创建失败（%s）\n", StatusName(made));
    tcp->Close();
    return IsOk(made) ? Status::Internal : made;
  }
  std::unique_ptr<TlsServerProvider> provider(raw_provider);
  // 握手在交给 Channel 之前完成：Channel 只会看到一条已加密、已验身份（若要求双向）的流。
  TlsStream* raw_stream = nullptr;
  const Status handshaken = provider->HandshakeServer(tcp.get(), handshake_timeout_ms, &raw_stream);
  if (!IsOk(handshaken) || raw_stream == nullptr) {
    std::printf("session_tls=failed role=host\n");
    std::fflush(stdout);
    tcp->Close();
    return IsOk(handshaken) ? Status::Internal : handshaken;
  }
  std::unique_ptr<TlsStream> stream(raw_stream);
  const std::string_view peer_pin = stream->PeerPin();
  const std::string version(stream->NegotiatedVersion());
  if (info != nullptr) {
    info->negotiated_version = version;
    info->peer_pin.assign(peer_pin);
  }
  std::printf("session_tls=%s role=host peer_pin=%.*s\n", version.c_str(),
              static_cast<int>(peer_pin.size()), peer_pin.data());
  std::fflush(stdout);
  auto socket = std::make_unique<TlsSocket>(std::move(tcp), std::move(stream));
  (void)socket->SetTimeout(5000, 30000);
  *out = std::move(socket);
  return Status::Ok;
}

}  // namespace transport
}  // namespace nycdesk
