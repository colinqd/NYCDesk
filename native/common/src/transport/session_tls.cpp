// 会话通道 TLS 建链的实现（客户端 Dial / 服务端 Accept）。
//
// 这一层只做三件事：把"用不用 TLS"变成一次显式判断、把 pin 校验交给握手、把结果打成
// `session_tls=` 一行。协议、媒体、输入一概不碰 —— 它们看到的是一个已完成握手的 Socket。

#include "nycdesk/transport/session_tls.hpp"

#include <cstdio>
#include <utility>

#include "nycdesk/transport/tls.hpp"
#include "nycdesk/transport/tls_provider.hpp"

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
    // 会话 pin 自 2026-12-03（方案 §P1）降为可选：留空由 SRP-6a + 配对码认身份。
    // 但**认证不能两头都空**——既没有 pin 又没有码的 TLS 只挡被动窃听、挡不住冒充，
    // 而它看起来是安全的，比明文更危险。所以这条拒绝保留，判据从「pin 必填」改成
    // 「至少有一头」。
    if (!config.srp_authenticates) {
      return "TLS 已开启但既没有对端 SPKI pin 也没有配对码：认证不能两头都空"
             "（填 64 位 hex 的 --peer-tls-pin，或给配对码走 SRP；明文请显式 --insecure-plaintext）";
    }
    return {};
  }
  if (!IsHexPin(config.peer_spki_pin_sha256_hex)) {
    return "对端 SPKI pin 必须是 64 位十六进制（SPKI DER 的 SHA-256）；留空表示交给配对码认证";
  }
  return {};
}

// 钉不钉身份只在这里判一次：pin 非空 = 钉叶子，空 = 不钉（身份交给 SRP，见 SessionTlsConfig）。
PeerPinSubject PinSubjectFor(const SessionTlsConfig& tls) {
  return tls.peer_spki_pin_sha256_hex.empty() ? PeerPinSubject::kNone : PeerPinSubject::kLeaf;
}

// 失败路径也要把「对端是谁」交出去：错 pin 的用户唯一能做的是把配置改成实际指纹。
void RecordObserved(const std::string& observed, SessionTlsInfo* info) {
  if (info != nullptr && !observed.empty()) {
    info->peer_pin = observed;
  }
}

Status DialSession(const Endpoint& endpoint, const SessionTlsConfig& tls, std::uint32_t connect_timeout_ms,
                   Socket** out, SessionTlsInfo* info) {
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
  std::string observed_pin;
  const Status dialed =
      // 会话身份是**自签叶子**（进程内一次性证书或运维部署的 PFX），没有中间 CA 可钉，
      // 因此这里显式保持 kLeaf——与信令那条路的 kIssuerCA 是两种口径，不能混用。
      DialTls(endpoint, tls.peer_spki_pin_sha256_hex, connect_timeout_ms, out, &negotiated,
              PinSubjectFor(tls), &observed_pin);
  if (!IsOk(dialed)) {
    // 具体原因（TLS_PIN_MISMATCH / 协商版本不符 / 读记录失败）由 TLS 实现打在 stderr，
    // 这里只补一条带结论的行，脚本与人都能直接判读"没连上的是哪一段"。
    std::printf("session_tls=failed role=client peer=%s:%u\n", endpoint.host,
                static_cast<unsigned>(endpoint.port));
    std::fflush(stdout);
    RecordObserved(observed_pin, info);
    return dialed;
  }
  TlsSocket* socket = dynamic_cast<TlsSocket*>(*out);
  const std::string_view peer_pin = socket == nullptr ? std::string_view() : socket->peer_pin();
  std::printf("session_tls=%s role=client peer=%s:%u peer_pin=%.*s\n", negotiated.c_str(), endpoint.host,
              static_cast<unsigned>(endpoint.port), static_cast<int>(peer_pin.size()), peer_pin.data());
  std::fflush(stdout);
  if (info != nullptr) {
    info->negotiated_version = negotiated;
    info->peer_pin.assign(peer_pin);
  }
  return Status::Ok;
}

Status DialSessionOver(std::unique_ptr<Socket> tcp, const SessionTlsConfig& tls, const char* target_name,
                       const char* transport, std::uint32_t handshake_timeout_ms, Socket** out,
                       SessionTlsInfo* info) {
  if (tcp == nullptr || out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (!SessionTlsConfigError(tls).empty()) {
    return Status::InvalidArgument;
  }
  if (!tls.enabled) {
    // 中继 + 明文：这条组合是允许的（开发/回环），但必须显式告警 —— 中继只看字节，
    // 明文意味着**中继看得到画面与键鼠**，与直连明文的风险等级不同。
    WarnPlaintext("client");
    std::fprintf(stderr, "warning: 中继通道为明文，中继可读到会话内容（仅限开发/回环）\n");
    *out = tcp.release();
    return Status::Ok;
  }
  // target_name 为空是合法的：打洞出来的流没有 DNS 名，身份由 pin 承担（SNI 无意义）。
  // 以前这里把它当参数错误 —— `DialSessionOverPunchedUdp` 永远返回 InvalidArgument，
  // 打洞成功后的会话 TLS 一次都没跑起来；两端表现为"握手读记录超时"（NYCD-166 实测）。
  if (target_name == nullptr) {
    return Status::InvalidArgument;
  }
  TlsProvider* raw_provider = nullptr;
  const Status made = CreateTlsProvider(&raw_provider);
  if (!IsOk(made) || raw_provider == nullptr) {
    tcp->Close();
    return IsOk(made) ? Status::Internal : made;
  }
  auto socket = std::make_unique<TlsSocket>(std::move(tcp), std::unique_ptr<TlsProvider>(raw_provider));
  const std::uint32_t timeout_ms = handshake_timeout_ms == 0 ? 5000u : handshake_timeout_ms;
  const Status handshaken = socket->Handshake(target_name, tls.peer_spki_pin_sha256_hex, timeout_ms,
                                              PinSubjectFor(tls));
  if (!IsOk(handshaken)) {
    RecordObserved(std::string(socket->peer_pin()), info);
    std::printf("session_tls=failed role=client transport=%s\n", transport);
    std::fflush(stdout);
    socket->Close();
    return handshaken;
  }
  (void)socket->SetTimeout(5000, 30000);
  std::printf("session_tls=%s role=client transport=%s peer_pin=%.*s\n",
              std::string(socket->negotiated_version()).c_str(), transport,
              static_cast<int>(socket->peer_pin().size()), socket->peer_pin().data());
  std::fflush(stdout);
  if (info != nullptr) {
    info->negotiated_version = std::string(socket->negotiated_version());
    info->peer_pin.assign(socket->peer_pin());
  }
  *out = socket.release();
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
