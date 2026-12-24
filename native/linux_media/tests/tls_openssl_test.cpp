// TLS（OpenSSL）套件：握手、pin 校验、版本纪律、双向认证与设备身份。
//
// 口径：断言的是**调用方看到的结果**（Status 与能不能读到字节），不是 OpenSSL 的内部状态。
// 三条必须验到的：
//   1. pin 不符 → PinMismatch（不是 IoError，也不是「连上了再说」）；
//   2. 钉签发 CA 但服务端只发叶子 → ChainIncomplete（**不**退化成钉叶子）；
//   3. 握手成功后两端读到同一段字节，且版本是 1.3。
//
// 身份用例只碰临时目录（mkdtemp），不往用户 HOME 里写任何东西。

#include "forwarding_socket.hpp"
#include "mini_test.hpp"
#include "partial_send_socket.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <openssl/pkcs12.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <sys/socket.h>

#include <sys/stat.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "nycdesk/common/hex.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/platform/device_identity.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls.hpp"
#include "nycdesk/transport/tls_provider.hpp"
#include "openssl_internal.hpp"

namespace {

// 裸 OpenSSL 客户端收到的握后票据条数（回调里累加，测试主体断言它为 0）。
int g_tickets_seen = 0;

using nycdesk::ByteSpan;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::platform::DeleteDeviceIdentity;
using nycdesk::platform::LoadOrCreateDeviceIdentity;
using nycdesk::platform::LoadHandshakeIdentity;
using nycdesk::transport::CreateTlsProvider;
using nycdesk::transport::CreateTlsServerIdentity;
using nycdesk::transport::Dial;
using nycdesk::transport::DialTls;
using nycdesk::transport::Endpoint;
using nycdesk::transport::OpenListener;
using nycdesk::transport::PeerPinSubject;
using nycdesk::transport::TlsProvider;
using nycdesk::transport::TlsServerIdentity;
using nycdesk::transport::DeleteStoredTlsIdentity;
using nycdesk::transport::TlsServerIdentityInfo;
using nycdesk::transport::TlsServerIdentityOptions;
using nycdesk::transport::TlsServerProvider;
using nycdesk::transport::TlsStream;
using nycdesk::transport::TlsSocket;

// 一次握手的服务端：监听 → 接受 → 握手 → 回一段字节。结果通过 shared_ptr 交回主线程。
struct ServerOutcome {
  Status accepted{Status::IoError};
  Status handshaked{Status::IoError};
  std::string version;
  std::string peer_pin;
  std::string received;
  Status write_status{Status::IoError};
};

// 监听器由主线程先建好再交给服务端线程：先「占端口→关掉→再开」会有竞态，
// 客户端可能赶在服务端 bind 之前 Dial，得到的是一次莫名其妙的连接拒绝。
std::shared_ptr<ServerOutcome> RunServerOnce(std::shared_ptr<nycdesk::transport::Listener> listener,
                                             TlsServerIdentity* identity, const std::string& echo) {
  auto outcome = std::make_shared<ServerOutcome>();
  if (listener == nullptr) {
    outcome->accepted = Status::InvalidArgument;
    return outcome;
  }
  nycdesk::transport::Socket* raw = nullptr;
  outcome->accepted = listener->Accept(&raw, 5000);
  if (!nycdesk::IsOk(outcome->accepted) || raw == nullptr) {
    return outcome;
  }
  std::unique_ptr<nycdesk::transport::Socket> tcp(raw);
  TlsServerProvider* provider = nullptr;
  const Status made = identity->MakeProvider(&provider);
  if (!nycdesk::IsOk(made) || provider == nullptr) {
    outcome->handshaked = made;
    return outcome;
  }
  std::unique_ptr<TlsServerProvider> provider_guard(provider);
  TlsStream* stream = nullptr;
  outcome->handshaked = provider->HandshakeServer(tcp.get(), 5000, &stream);
  if (!nycdesk::IsOk(outcome->handshaked) || stream == nullptr) {
    return outcome;
  }
  std::unique_ptr<TlsStream> stream_guard(stream);
  outcome->version = std::string(stream->NegotiatedVersion());
  outcome->peer_pin = std::string(stream->PeerPin());

  // 读客户端发来的 "ping"，回 "pong"。
  char buffer[32] = {0};
  std::size_t got = 0;
  (void)stream->SetTimeout(2000, 2000);
  const Status read_status = stream->Read(buffer, sizeof(buffer), &got);
  if (nycdesk::IsOk(read_status) && got > 0) {
    outcome->received.assign(buffer, got);
  }
  outcome->write_status = stream->Write(MakeSpan(reinterpret_cast<const std::uint8_t*>(echo.data()), echo.size()));
  return outcome;
}

Endpoint MakeEndpoint(std::uint16_t port) {
  Endpoint endpoint;
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
  endpoint.port = port;
  return endpoint;
}

// port=0 让内核分配端口（避免与别的进程抢固定端口），监听器本身交给服务端线程用。
std::shared_ptr<nycdesk::transport::Listener> MakeListener(std::uint16_t* port) {
  nycdesk::transport::Listener* raw = nullptr;
  if (!nycdesk::IsOk(OpenListener("127.0.0.1", 0, &raw)) || raw == nullptr) {
    return nullptr;
  }
  if (port != nullptr) {
    *port = raw->bound_port();
  }
  return std::shared_ptr<nycdesk::transport::Listener>(raw);
}

TEST(tls_openssl_handshake_round_trip_with_pin) {
  TlsServerIdentity* raw_identity = nullptr;
  TlsServerIdentityOptions options;
  const Status created = CreateTlsServerIdentity(options, &raw_identity);
  CHECK_EQ(created, Status::Ok);
  if (!nycdesk::IsOk(created) || raw_identity == nullptr) {
    return;
  }
  std::unique_ptr<TlsServerIdentity> identity(raw_identity);
  const std::string pin(identity->SpkiPin());
  std::fprintf(stdout, "  server spki pin: %s\n", pin.c_str());
  CHECK_EQ(pin.size(), static_cast<std::size_t>(64));

  std::uint16_t port = 0;
  const auto listener = MakeListener(&port);
  CHECK(listener != nullptr);
  CHECK(port != 0);
  std::shared_ptr<ServerOutcome> outcome;
  std::thread server([&]() { outcome = RunServerOnce(listener, identity.get(), "pong"); });

  // 客户端：连上 → 握手（钉叶子）→ 发 "ping" → 读回 "pong"。
  const Endpoint endpoint = MakeEndpoint(port);
  nycdesk::transport::Socket* raw_socket = nullptr;
  const Status dialed = Dial(endpoint, 5000, &raw_socket);
  CHECK_EQ(dialed, Status::Ok);
  if (!nycdesk::IsOk(dialed) || raw_socket == nullptr) {
    server.join();
    return;
  }
  std::unique_ptr<nycdesk::transport::Socket> socket(raw_socket);
  TlsProvider* raw_provider = nullptr;
  CHECK_EQ(CreateTlsProvider(&raw_provider), Status::Ok);
  std::unique_ptr<TlsProvider> provider(raw_provider);
  const Status handshaked = provider->Handshake(socket.get(), "127.0.0.1", pin, PeerPinSubject::kLeaf, 5000);
  CHECK_EQ(handshaked, Status::Ok);
  std::fprintf(stdout, "  client version=%s peer_pin=%.16s...\n",
               std::string(provider->NegotiatedVersion()).c_str(), std::string(provider->PeerPin()).c_str());
  CHECK(std::string(provider->NegotiatedVersion()) == "1.3");
  CHECK(std::string(provider->PeerPin()) == pin);

  const std::string ping = "ping";
  CHECK_EQ(provider->Write(MakeSpan(reinterpret_cast<const std::uint8_t*>(ping.data()), ping.size())), Status::Ok);
  char buffer[32] = {0};
  std::size_t got = 0;
  (void)provider->SetTimeout(2000, 2000);
  Status read_status = Status::Timeout;
  for (int attempt = 0; attempt < 20 && got == 0; ++attempt) {
    read_status = provider->Read(buffer, sizeof(buffer), &got);
    if (!nycdesk::IsOk(read_status)) {
      break;
    }
  }
  CHECK_EQ(read_status, Status::Ok);
  std::fprintf(stdout, "  client received=\"%s\"\n", buffer);
  CHECK(std::string(buffer, got) == "pong");
  provider->Close();
  server.join();

  CHECK_EQ(outcome->handshaked, Status::Ok);
  CHECK(std::string(outcome->version) == "1.3");
  CHECK(outcome->received == "ping");
  CHECK_EQ(outcome->write_status, Status::Ok);
}

TEST(tls_openssl_pin_mismatch_is_reported_as_pin_mismatch) {
  TlsServerIdentity* raw_identity = nullptr;
  TlsServerIdentityOptions options;
  CHECK_EQ(CreateTlsServerIdentity(options, &raw_identity), Status::Ok);
  if (raw_identity == nullptr) {
    return;
  }
  std::unique_ptr<TlsServerIdentity> identity(raw_identity);
  std::uint16_t port = 0;
  const auto listener = MakeListener(&port);
  CHECK(listener != nullptr);
  std::shared_ptr<ServerOutcome> outcome;
  std::thread server([&]() { outcome = RunServerOnce(listener, identity.get(), "pong"); });

  const Endpoint endpoint = MakeEndpoint(port);
  nycdesk::transport::Socket* raw_socket = nullptr;
  if (!nycdesk::IsOk(Dial(endpoint, 5000, &raw_socket)) || raw_socket == nullptr) {
    server.join();
    CHECK(false);
    return;
  }
  std::unique_ptr<nycdesk::transport::Socket> socket(raw_socket);
  TlsProvider* raw_provider = nullptr;
  CHECK_EQ(CreateTlsProvider(&raw_provider), Status::Ok);
  std::unique_ptr<TlsProvider> provider(raw_provider);
  const std::string wrong_pin(64, 'a');
  const Status handshaked = provider->Handshake(socket.get(), "127.0.0.1", wrong_pin, PeerPinSubject::kLeaf, 5000);
  // 必须是 PinMismatch：IoError 会把「连错了服务端」报成「连不上」，排查方向完全相反。
  CHECK_EQ(handshaked, Status::PinMismatch);
  // 失败后不许留下可读写的流。
  char buffer[8] = {0};
  std::size_t got = 1;
  CHECK_EQ(provider->Read(buffer, sizeof(buffer), &got), Status::IoError);
  provider->Close();
  server.join();
}

TEST(tls_openssl_ca_pin_without_chain_is_chain_incomplete) {
  TlsServerIdentity* raw_identity = nullptr;
  TlsServerIdentityOptions options;
  CHECK_EQ(CreateTlsServerIdentity(options, &raw_identity), Status::Ok);
  if (raw_identity == nullptr) {
    return;
  }
  std::unique_ptr<TlsServerIdentity> identity(raw_identity);
  std::uint16_t port = 0;
  const auto listener = MakeListener(&port);
  CHECK(listener != nullptr);
  std::shared_ptr<ServerOutcome> outcome;
  std::thread server([&]() { outcome = RunServerOnce(listener, identity.get(), "pong"); });

  const Endpoint endpoint = MakeEndpoint(port);
  nycdesk::transport::Socket* raw_socket = nullptr;
  if (!nycdesk::IsOk(Dial(endpoint, 5000, &raw_socket)) || raw_socket == nullptr) {
    server.join();
    CHECK(false);
    return;
  }
  std::unique_ptr<nycdesk::transport::Socket> socket(raw_socket);
  TlsProvider* raw_provider = nullptr;
  CHECK_EQ(CreateTlsProvider(&raw_provider), Status::Ok);
  std::unique_ptr<TlsProvider> provider(raw_provider);
  // 自签服务端只发叶子：要求钉 CA 时必须报 ChainIncomplete，而不是「pin 不符」，
  // 更不是「退化去比叶子」。
  const Status handshaked =
      provider->Handshake(socket.get(), "127.0.0.1", identity->SpkiPin(), PeerPinSubject::kIssuerCA, 5000);
  CHECK_EQ(handshaked, Status::ChainIncomplete);
  provider->Close();
  server.join();
}

TEST(tls_openssl_identity_is_stable_and_deletable) {
  // 临时目录：不碰用户 HOME（与「测试不许在用户机器上留持久状态」同一条纪律）。
  char pattern[] = "/tmp/nycdesk-identity-XXXXXX";
  const char* created_dir = ::mkdtemp(pattern);
  CHECK(created_dir != nullptr);
  if (created_dir == nullptr) {
    return;
  }
  const std::string directory(created_dir);

  const auto first = LoadOrCreateDeviceIdentity(directory);
  CHECK_EQ(static_cast<int>(first.status), static_cast<int>(nycdesk::platform::IdentityStatus::kCreated));
  CHECK_EQ(first.identity.public_key_spki.size(), static_cast<std::size_t>(91));
  CHECK_EQ(first.identity.fingerprint_sha256_hex.size(), static_cast<std::size_t>(64));
  std::fprintf(stdout, "  fingerprint=%.16s...\n", first.identity.fingerprint_sha256_hex.c_str());

  // 第二次必须读回同一把（跨进程稳定的前提）。
  const auto second = LoadOrCreateDeviceIdentity(directory);
  CHECK_EQ(static_cast<int>(second.status), static_cast<int>(nycdesk::platform::IdentityStatus::kLoaded));
  CHECK(second.identity.fingerprint_sha256_hex == first.identity.fingerprint_sha256_hex);
  CHECK(second.identity.public_key_spki == first.identity.public_key_spki);

  // 删除后重建：指纹必须变（身份换了的判据）。
  std::string error;
  CHECK(DeleteDeviceIdentity(directory, &error));
  const auto third = LoadOrCreateDeviceIdentity(directory);
  CHECK_EQ(static_cast<int>(third.status), static_cast<int>(nycdesk::platform::IdentityStatus::kCreated));
  CHECK(third.identity.fingerprint_sha256_hex != first.identity.fingerprint_sha256_hex);

  // 收尾：删掉自己建的文件与目录（失败路径也要走到）。
  (void)DeleteDeviceIdentity(directory, &error);
  ::rmdir(directory.c_str());

  // 拿不到目录时必须如实报 kNotReady（不是空密钥）。
  const auto missing = LoadOrCreateDeviceIdentity("/proc/nycdesk-should-fail");
  CHECK_EQ(static_cast<int>(missing.status), static_cast<int>(nycdesk::platform::IdentityStatus::kNotReady));
  CHECK(!missing.error.empty());
}

// 持久会话身份（NYCD-171）：同一份文件 → 同一个 SPKI；损坏 → 明确失败且**不**重建。
//
// 主控端的 TOFU 判据是「指纹变了就必须拒绝」，所以「跨重启一模一样」是产品前提；
// 反过来，文件坏掉时静默重建会把正常的一次崩溃恢复变成一次身份变更事故。
// 跨进程的另一半证据见交付报告与 docs/session-identity.md §7（同一份身份起两次宿主，spki_pin= 相同）。
TEST(tls_openssl_stored_identity_persists_and_fails_closed) {
  char pattern[] = "/tmp/nycdesk-tls-identity-XXXXXX";
  const char* created_dir = ::mkdtemp(pattern);
  CHECK(created_dir != nullptr);
  if (created_dir == nullptr) {
    return;
  }
  const std::string directory(created_dir);
  const std::string base = directory + "/host-identity";
  const std::string pfx_path = base + ".pfx";

  auto load = [&base](TlsServerIdentity** out, TlsServerIdentityInfo* info, Status* status) {
    TlsServerIdentityOptions options;
    options.stored_identity_path = base;
    *out = nullptr;
    *info = TlsServerIdentityInfo();
    *status = CreateTlsServerIdentity(options, out, info);
    return nycdesk::IsOk(*status) && *out != nullptr;
  };

  std::string pin_first;
  {
    TlsServerIdentity* raw = nullptr;
    TlsServerIdentityInfo info;
    Status status = Status::Internal;
    CHECK(load(&raw, &info, &status));
    if (raw == nullptr) {
      (void)rmdir(directory.c_str());
      return;
    }
    std::unique_ptr<TlsServerIdentity> identity(raw);
    CHECK(info.created_first_time);
    CHECK(info.identity_file == pfx_path);
    pin_first.assign(identity->SpkiPin());
    CHECK_EQ(pin_first.size(), static_cast<std::size_t>(64));
    std::fprintf(stdout, "  stored pin=%.16s...\n", pin_first.c_str());
  }
  // 文件里就装着私钥：0600 是边界本身（Linux 上没有「不可导出」的内核开关）。
  struct stat info_stat;
  CHECK_EQ(::stat(pfx_path.c_str(), &info_stat), 0);
  CHECK_EQ(static_cast<int>(info_stat.st_mode & 0777), 0600);

  // 第二次加载：复用同一张证书，且不是「首次生成」。
  {
    TlsServerIdentity* raw = nullptr;
    TlsServerIdentityInfo info;
    Status status = Status::Internal;
    CHECK(load(&raw, &info, &status));
    if (raw != nullptr) {
      std::unique_ptr<TlsServerIdentity> identity(raw);
      CHECK(!info.created_first_time);
      CHECK(std::string(identity->SpkiPin()) == pin_first);
    }
  }

  // 损坏：证书文件写成垃圾 → 必须失败、给出原因，且**不**覆盖原文件。
  const std::string junk = "this is not a PKCS#12 file\n";
  {
    std::ofstream out(pfx_path, std::ios::binary | std::ios::trunc);
    out << junk;
  }
  {
    TlsServerIdentity* raw = nullptr;
    TlsServerIdentityInfo info;
    Status status = Status::Internal;
    CHECK(!load(&raw, &info, &status));
    CHECK(raw == nullptr);
    CHECK(!info.error.empty());
    std::fprintf(stdout, "  corrupt error=%s\n", info.error.c_str());
    std::ifstream back(pfx_path, std::ios::binary);
    const std::string content((std::istreambuf_iterator<char>(back)), std::istreambuf_iterator<char>());
    CHECK(content == junk);
  }

  // 显式重置（DeleteStoredTlsIdentity）之后才允许生成新身份，且指纹必须不同。
  std::string error;
  CHECK_EQ(DeleteStoredTlsIdentity(base, &error), Status::Ok);
  CHECK_EQ(::access(pfx_path.c_str(), F_OK), -1);
  {
    TlsServerIdentity* raw = nullptr;
    TlsServerIdentityInfo info;
    Status status = Status::Internal;
    CHECK(load(&raw, &info, &status));
    if (raw != nullptr) {
      std::unique_ptr<TlsServerIdentity> identity(raw);
      CHECK(info.created_first_time);
      std::fprintf(stdout, "  regenerated pin=%.16s...\n", std::string(identity->SpkiPin()).c_str());
      CHECK(std::string(identity->SpkiPin()) != pin_first);
    }
  }

  // 收尾：删掉自己建的文件与目录（失败路径也要走到）。
  (void)DeleteStoredTlsIdentity(base, &error);
  (void)::rmdir(directory.c_str());
}

// 回归：服务端握手后**不得**发 TLS 1.3 NewSessionTicket。
//
// 为什么这条必须单独钉住：Windows Schannel 收到握后票据会把连接判成非法消息
// （0x80090317 «消息意外或格式错误»），现象是「TLS 1.3 握手成功、pin 也验过，然后
// 一帧都收不到、reconnects 一路涨」—— Linux 宿主 + Windows 主控的跨平台组合 100% 撞上。
// 而「服务端发不发票据」在两端都看不见：OpenSSL 不打印，Schannel 只给一个错误码。
//
// 断言口径是**线上字节**：客户端开 session cache，收到票据时 OpenSSL 会回调
// new_session_cb；未修复时握手后立刻会来两条，修好之后一条都没有。
TEST(tls_server_sends_no_post_handshake_session_ticket) {
  g_tickets_seen = 0;
  TlsServerIdentity* raw_identity = nullptr;
  TlsServerIdentityOptions options;
  const Status created = CreateTlsServerIdentity(options, &raw_identity);
  CHECK_EQ(created, Status::Ok);
  if (!nycdesk::IsOk(created) || raw_identity == nullptr) {
    return;
  }
  std::unique_ptr<TlsServerIdentity> identity(raw_identity);

  std::uint16_t port = 0;
  const auto listener = MakeListener(&port);
  CHECK(listener != nullptr);
  if (listener == nullptr) {
    return;
  }

  // 服务端：握手完成后**什么都不发**，把连接挂住一小会儿让握后消息有机会落地，然后关。
  std::thread server([&]() {
    nycdesk::transport::Socket* raw = nullptr;
    if (!nycdesk::IsOk(listener->Accept(&raw, 5000)) || raw == nullptr) {
      return;
    }
    std::unique_ptr<nycdesk::transport::Socket> tcp(raw);
    TlsServerProvider* provider = nullptr;
    if (!nycdesk::IsOk(identity->MakeProvider(&provider)) || provider == nullptr) {
      return;
    }
    std::unique_ptr<TlsServerProvider> provider_guard(provider);
    TlsStream* stream = nullptr;
    if (!nycdesk::IsOk(provider->HandshakeServer(tcp.get(), 5000, &stream)) || stream == nullptr) {
      return;
    }
    std::unique_ptr<TlsStream> stream_guard(stream);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
  });

  // 客户端用**裸 OpenSSL**：本产品的 TlsProvider 不暴露「收到过票据」这件事，
  // 而这条缺陷恰恰是「两端都看不见」。session cache 打开，票据一到就回调。
  SSL_CTX* client_ctx = SSL_CTX_new(TLS_client_method());
  CHECK(client_ctx != nullptr);
  if (client_ctx == nullptr) {
    server.join();
    return;
  }
  SSL_CTX_set_min_proto_version(client_ctx, TLS1_3_VERSION);
  SSL_CTX_set_max_proto_version(client_ctx, TLS1_3_VERSION);
  SSL_CTX_set_verify(client_ctx, SSL_VERIFY_NONE, nullptr);
  SSL_CTX_set_session_cache_mode(client_ctx, SSL_SESS_CACHE_CLIENT);
  SSL_CTX_sess_set_new_cb(client_ctx, [](SSL* /*ssl*/, SSL_SESSION* session) -> int {
    if (session != nullptr) {
      SSL_SESSION_free(session);  // 回调拿到的是引用计数 +1 的副本，必须自己释放
    }
    ++g_tickets_seen;
    return 1;  // 1 = 已自行接管该 session
  });

  // 裸 BSD socket：本产品的 Socket 抽象不暴露原生 fd，而这条用例要比的是线上字节。
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  CHECK(fd >= 0);
  int connected = -1;
  if (fd >= 0) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    connected = ::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address));
  }
  CHECK_EQ(connected, 0);
  SSL* ssl = SSL_new(client_ctx);
  CHECK(ssl != nullptr);
  if (ssl != nullptr) {
    SSL_set_fd(ssl, fd);
    const int ok = SSL_connect(ssl);
    std::fprintf(stdout, "  raw client handshake ok=%d version=%s\n", ok, SSL_get_version(ssl));
    CHECK_EQ(ok, 1);
    // 读一下：握后票据只有读的时候才会被 OpenSSL 处理掉。超时/对端关闭都算正常。
    char buffer[16];
    (void)SSL_read(ssl, buffer, sizeof(buffer));
    std::fprintf(stdout, "  tickets seen=%d\n", g_tickets_seen);
    SSL_free(ssl);
  }
  if (fd >= 0) {
    ::close(fd);
  }
  SSL_CTX_free(client_ctx);
  server.join();
  // 0 = 服务端没有发握后票据（跨平台要求）；非 0 会在 Schannel 上把整条链路判死。
  CHECK_EQ(g_tickets_seen, 0);
}


// 一条"每次只肯吃 4 KB"的连接：模拟内核发送缓冲快满时的真实链路。
// 为什么包一层而不是调小 SO_SNDBUF：上限必须**确定**，否则用例会随内核自动调优漂移，
// 变成"这台机器上过、另一台上飘"的假绿。
// SendSome 故意按旧 UdpStream 的坏习惯在只收下一部分时返回 Busy：TLS 记录层必须消费
// *sent 并继续推进，不能把 Busy 当硬错误（NYCD-331）。
// 慢对端下的 WriteSome（NYCD-132）：4 MB 穿过一条一次只吃 4 KB 的连接，
// 必须**累计交出 4 MB 且一次都不报错**，服务端逐字节收齐。
//
// 红点（怎么让它红过）：把 `OpenSslStream::WriteSome` 里"BIO 还塞不下 → Ok(0)"那一条
// 改成返回 IoError（等于把"这一拍推不完"当成链路故障），这个用例立刻红在
// `first_error == Ok` 与 `written_total == kTotal` 上。Windows 侧的等价用例是
// channel_write_stall_keeps_link_open_and_loses_nothing。
TEST(tls_openssl_write_some_through_a_slow_peer) {
  constexpr std::size_t kTotal = 4u << 20;
  constexpr std::size_t kCap = 4096;

  TlsServerIdentity* raw_identity = nullptr;
  TlsServerIdentityOptions options;
  const Status created = CreateTlsServerIdentity(options, &raw_identity);
  CHECK_EQ(created, Status::Ok);
  if (!nycdesk::IsOk(created) || raw_identity == nullptr) {
    return;
  }
  std::unique_ptr<TlsServerIdentity> identity(raw_identity);
  const std::string pin(identity->SpkiPin());

  std::uint16_t port = 0;
  const auto listener = MakeListener(&port);
  CHECK(listener != nullptr);
  CHECK(port != 0);

  std::size_t server_bytes = 0;
  Status server_drain = Status::IoError;
  // 收齐就置位：客户端要靠它决定"尾巴推完了没有"，否则只能猜（见下面的收尾循环）。
  std::atomic<bool> server_done{false};
  std::atomic<bool> stop{false};
  std::thread server([&]() {
    nycdesk::transport::Socket* raw = nullptr;
    const Status accepted = listener->Accept(&raw, 5000);
    if (!nycdesk::IsOk(accepted) || raw == nullptr) {
      server_drain = accepted;
      return;
    }
    std::unique_ptr<nycdesk::transport::Socket> tcp(raw);
    TlsServerProvider* provider = nullptr;
    if (!nycdesk::IsOk(identity->MakeProvider(&provider)) || provider == nullptr) {
      server_drain = Status::Internal;
      return;
    }
    std::unique_ptr<TlsServerProvider> provider_guard(provider);
    TlsStream* stream = nullptr;
    const Status handshaked = provider->HandshakeServer(tcp.get(), 5000, &stream);
    if (!nycdesk::IsOk(handshaked) || stream == nullptr) {
      server_drain = handshaked;
      return;
    }
    std::unique_ptr<TlsStream> stream_guard(stream);
    (void)stream->SetTimeout(2000, 2000);
    std::vector<std::uint8_t> buffer(65536);
    while (server_bytes < kTotal && !stop.load()) {
      std::size_t got = 0;
      const Status status = stream->Read(buffer.data(), buffer.size(), &got);
      if (status == Status::Timeout) {
        continue;   // 空轮询是正常状态，不是链路故障
      }
      if (!nycdesk::IsOk(status)) {
        server_drain = status;
        return;
      }
      for (std::size_t index = 0; index < got; ++index) {
        const std::size_t offset = server_bytes + index;
        if (offset < kTotal && buffer[index] != static_cast<std::uint8_t>(offset * 31u + 7u)) {
          server_drain = Status::IoError;   // 顺序错了：半写把流写坏就是这个形态
          return;
        }
      }
      server_bytes += got;
    }
    server_drain = server_bytes == kTotal ? Status::Ok : server_drain;
    server_done.store(server_bytes == kTotal);
  });

  const Endpoint endpoint = MakeEndpoint(port);
  nycdesk::transport::Socket* raw_socket = nullptr;
  const Status dialed = Dial(endpoint, 5000, &raw_socket);
  CHECK_EQ(dialed, Status::Ok);
  if (!nycdesk::IsOk(dialed) || raw_socket == nullptr) {
    server.join();
    return;
  }
  std::unique_ptr<nycdesk::transport::Socket> plain(raw_socket);
  std::unique_ptr<nycdesk::transport::Socket> capped(
      new PartialSendSocket(std::move(plain), kCap));
  TlsProvider* raw_provider = nullptr;
  CHECK_EQ(CreateTlsProvider(&raw_provider), Status::Ok);
  std::unique_ptr<TlsProvider> provider(raw_provider);
  const Status handshaked =
      provider->Handshake(capped.get(), "127.0.0.1", pin, PeerPinSubject::kLeaf, 5000);
  CHECK_EQ(handshaked, Status::Ok);
  if (!nycdesk::IsOk(handshaked)) {
    server.join();
    return;
  }

  std::vector<std::uint8_t> payload(kTotal);
  for (std::size_t index = 0; index < kTotal; ++index) {
    payload[index] = static_cast<std::uint8_t>(index * 31u + 7u);
  }

  std::size_t written_total = 0;
  std::size_t zero_rounds = 0;
  int calls = 0;
  Status first_error = Status::Ok;
  while (written_total < kTotal && calls < 200000) {
    std::size_t written = 0;
    const Status status = provider->WriteSome(
        MakeSpan(payload.data() + written_total, kTotal - written_total), &written);
    ++calls;
    if (!nycdesk::IsOk(status)) {
      first_error = status;   // 推不完被当成故障：这正是要钉住的那条
      break;
    }
    written_total += written;
    if (written == 0) {
      ++zero_rounds;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  std::fprintf(stdout, "  write_some calls=%d written=%zu zero_rounds=%zu\n", calls, written_total,
               zero_rounds);
  CHECK_EQ(first_error, Status::Ok);
  CHECK_EQ(written_total, kTotal);
  // 4 KB 的连接上不可能每次调用都有进展：这条路真的走到了才说明用例在测它。
  CHECK(zero_rounds > 0);

  // 收尾：`written_total` 到 4 MB 只表示"TLS 层收下了"，最后那截可能还在本层的出站 FIFO 里。
  // 契约就是"交给本层的不许重发"，所以这里用空 span 继续驱动它把尾巴推完（与 Channel
  // 每拍调一次 SendSome 是同一条路径），推到服务端收齐为止。
  for (int round = 0; round < 3000 && !server_done.load(); ++round) {
    std::size_t ignored = 0;
    const Status status = provider->WriteSome(MakeSpan(payload.data() + kTotal, 0), &ignored);
    CHECK_EQ(status, Status::Ok);
    if (!nycdesk::IsOk(status)) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  stop.store(true);
  provider->Close();
  server.join();
  std::fprintf(stdout, "  server_bytes=%zu drain=%d\n", server_bytes,
               static_cast<int>(server_drain));
  CHECK_EQ(server_drain, Status::Ok);
  CHECK_EQ(server_bytes, kTotal);
}

// ---------------------------------------------------------------------------
// 钉中间 CA 的身份判据（NYCD-254）：pin 匹配**不足以**证明对面是谁，还必须验证
// 叶子确实由被 pin 的那张 CA 签发。
//
// 为什么这组用例要自己造服务端：产品服务端身份只从 PKCS#12 里取一份叶子
// （LoadPfxIdentity 丢弃 PKCS12_parse 返回的 extra），产生不出「真 CA 在链上、
// 叶子却不是它签的」这种形态 —— 而它恰恰是 P0 本身。下面的夹具只做一件事：
// 把给定的证书序列原样出示给客户端（顺序即给定顺序，2026-12-13 实测 OpenSSL 3.0.2
// 的 TLS 1.3 服务端确实原样发送 add1_chain_cert 进来的证书）。
// ---------------------------------------------------------------------------

struct CertPair {
  EVP_PKEY* key{nullptr};
  X509* cert{nullptr};
  CertPair() = default;
  CertPair(const CertPair&) = delete;
  CertPair& operator=(const CertPair&) = delete;
  ~CertPair() {
    if (cert != nullptr) {
      X509_free(cert);
    }
    if (key != nullptr) {
      EVP_PKEY_free(key);
    }
  }
  explicit operator bool() const { return key != nullptr && cert != nullptr; }
};

// 建一张证书：issuer 为空 = 自签 CA，否则由 issuer 签的叶子。
//
// 夹具自己也得是**合法的 PKI 形态**（CA 带 basicConstraints/keyCertSign），而不是
// "能签就算 CA"：Windows 侧只校验签名，Go 侧的 IssuingCA 还要求 IsCA+keyCertSign，
// 同一批证书在两端都得是同一件事。
bool MakeCert(const char* cn, const CertPair* issuer, bool is_ca, CertPair* out) {
  static long serial = 0;
  EVP_PKEY* key = EVP_EC_gen("P-256");
  X509* cert = key == nullptr ? nullptr : X509_new();
  if (cert == nullptr) {
    EVP_PKEY_free(key);
    return false;
  }
  X509* issuer_cert = issuer == nullptr ? nullptr : issuer->cert;
  bool ok = ASN1_INTEGER_set(X509_get_serialNumber(cert), ++serial) == 1 &&
            X509_gmtime_adj(X509_getm_notBefore(cert), -60) != nullptr &&
            X509_gmtime_adj(X509_getm_notAfter(cert), 24L * 3600L) != nullptr &&
            X509_set_pubkey(cert, key) == 1;
  X509_NAME* subject = X509_get_subject_name(cert);
  ok = ok &&
       X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_ASC,
                                  reinterpret_cast<const unsigned char*>(cn), -1, -1, 0) == 1 &&
       X509_set_issuer_name(cert, issuer_cert != nullptr ? X509_get_subject_name(issuer_cert) : subject) == 1;
  if (ok) {
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, issuer_cert, cert, nullptr, nullptr, 0);
    X509_EXTENSION* basic = X509V3_EXT_conf_nid(nullptr, &ctx, NID_basic_constraints,
                                                is_ca ? "critical,CA:TRUE" : "critical,CA:FALSE");
    X509_EXTENSION* usage = X509V3_EXT_conf_nid(nullptr, &ctx, NID_key_usage,
                                                is_ca ? "critical,keyCertSign,cRLSign" : "critical,digitalSignature");
    ok = basic != nullptr && usage != nullptr && X509_add_ext(cert, basic, -1) == 1 &&
         X509_add_ext(cert, usage, -1) == 1;
    X509_EXTENSION_free(basic);
    X509_EXTENSION_free(usage);
  }
  ok = ok && X509_sign(cert, issuer != nullptr ? issuer->key : key, EVP_sha256()) > 0;
  if (!ok) {
    EVP_PKEY_free(key);
    X509_free(cert);
    return false;
  }
  out->key = key;
  out->cert = cert;
  return true;
}

// 与产品同一口径的 pin：DER 编码的 SubjectPublicKeyInfo 的 SHA-256（小写 hex）。
// 这里独立算一遍而不是调产品代码 —— 夹具若从被测实现取"期望值"，比的就是它自己。
std::string SpkiPinOf(X509* cert) {
  unsigned char* der = nullptr;
  const int length = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert), &der);
  if (length <= 0 || der == nullptr) {
    return std::string();
  }
  unsigned char digest[SHA256_DIGEST_LENGTH] = {0};
  unsigned int digest_length = 0;
  const bool hashed =
      EVP_Digest(der, static_cast<std::size_t>(length), digest, &digest_length, EVP_sha256(), nullptr) == 1;
  OPENSSL_free(der);
  return hashed ? nycdesk::HexLower(MakeSpan(digest, digest_length)) : std::string();
}

// 只做一件事的服务端：接一条连接，把给定证书序列发出去，然后把客户端发来的一小段
// 原样回一类字节。没有身份判据 —— 身份判据正是被测对象。
class ChainServer {
 public:
  ChainServer() = default;
  ChainServer(const ChainServer&) = delete;
  ChainServer& operator=(const ChainServer&) = delete;
  ~ChainServer() {
    Join();
    if (ctx_ != nullptr) {
      SSL_CTX_free(ctx_);
    }
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }

  bool Start(X509* leaf, EVP_PKEY* leaf_key, const std::vector<X509*>& extra_chain) {
    ctx_ = SSL_CTX_new(TLS_server_method());
    if (ctx_ == nullptr) {
      return false;
    }
    SSL_CTX_set_min_proto_version(ctx_, TLS1_3_VERSION);
    SSL_CTX_set_max_proto_version(ctx_, TLS1_3_VERSION);
    // 与产品服务端同一条跨平台要求（见 tls_server_sends_no_post_handshake_session_ticket）：
    // 握后不发 NewSessionTicket，否则 Schannel 侧会把连接判成非法消息。
    SSL_CTX_set_num_tickets(ctx_, 0);
    if (SSL_CTX_use_certificate(ctx_, leaf) != 1 || SSL_CTX_use_PrivateKey(ctx_, leaf_key) != 1) {
      return false;
    }
    for (X509* item : extra_chain) {
      if (SSL_CTX_add1_chain_cert(ctx_, item) != 1) {
        return false;
      }
    }
    fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd_ < 0) {
      return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;  // 内核分配端口：不与其他验证抢固定端口
    socklen_t length = sizeof(address);
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::getsockname(fd_, reinterpret_cast<sockaddr*>(&address), &length) != 0 ||
        ::listen(fd_, 1) != 0) {
      return false;
    }
    port_ = ntohs(address.sin_port);
    // accept 也要有上限：客户端连不上（Dial 失败）时，没有这条超时 `Join()` 会永久挂住，
    // 于是一次普通的连接失败会表现成"整轮测试卡死"，而不是一条有原因的红。
    timeval accept_timeout{5, 0};
    (void)::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &accept_timeout, sizeof(accept_timeout));
    thread_ = std::thread([this]() { Accept(); });
    return true;
  }

  std::uint16_t port() const { return port_; }

  void Join() {
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  // 服务端侧握手是否成功。客户端拒绝 pin 之前握手早已完成，所以它恒为 1 —— 这里是
  // 「真的握手了」的证据，防止用例因为服务端自己失败而"看起来拒绝了攻击"。
  int handshaked() const { return handshaked_.load(); }

 private:
  void Accept() {
    const int client = ::accept(fd_, nullptr, nullptr);
    if (client < 0) {
      return;
    }
    // 两个方向都设超时：任何一条用例都不许把整轮测试挂在一次阻塞读上。
    timeval timeout{5, 0};
    (void)::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    (void)::setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    SSL* ssl = SSL_new(ctx_);
    if (ssl != nullptr) {
      SSL_set_fd(ssl, client);
      handshaked_.store(SSL_accept(ssl) == 1 ? 1 : 0);
      if (handshaked_.load() == 1) {
        char buffer[16] = {0};
        const int got = SSL_read(ssl, buffer, sizeof(buffer));
        if (got == 4 && std::memcmp(buffer, "ping", 4) == 0) {
          (void)SSL_write(ssl, "pong", 4);
        }
      }
      SSL_free(ssl);
    }
    ::close(client);
  }

  SSL_CTX* ctx_{nullptr};
  int fd_{-1};
  std::uint16_t port_{0};
  std::thread thread_;
  std::atomic<int> handshaked_{0};
};

bool IsTlsIdentityFailure(Status status) {
  return status == Status::PinMismatch || status == Status::ChainIncomplete;
}

struct PinRunOutcome {
  Status status{Status::IoError};
  std::string peer_pin;
  std::string exchanged;
  int server_handshaked{0};
};

// 产品客户端连上「只出示这些证书」的服务端，钉中间 CA。
// 成功时要求 ping/pong 真的走通：「身份通过」与「这条流可用」是两件事，只看
// Status::Ok 会把"通过了但不可用"记成绿。
PinRunOutcome RunPinnedClientAgainst(X509* leaf, EVP_PKEY* leaf_key, const std::vector<X509*>& extra_chain,
                                    const std::string& pin) {
  PinRunOutcome outcome;
  ChainServer server;
  if (!server.Start(leaf, leaf_key, extra_chain)) {
    outcome.status = Status::Internal;
    return outcome;
  }
  nycdesk::transport::Socket* raw_socket = nullptr;
  const Status dialed = Dial(MakeEndpoint(server.port()), 5000, &raw_socket);
  if (!nycdesk::IsOk(dialed) || raw_socket == nullptr) {
    server.Join();
    outcome.status = nycdesk::IsOk(dialed) ? Status::IoError : dialed;
    return outcome;
  }
  std::unique_ptr<nycdesk::transport::Socket> socket(raw_socket);
  TlsProvider* raw_provider = nullptr;
  if (!nycdesk::IsOk(CreateTlsProvider(&raw_provider)) || raw_provider == nullptr) {
    server.Join();
    outcome.status = Status::Internal;
    return outcome;
  }
  std::unique_ptr<TlsProvider> provider(raw_provider);
  outcome.status = provider->Handshake(socket.get(), "127.0.0.1", pin, PeerPinSubject::kIssuerCA, 5000);
  outcome.peer_pin.assign(provider->PeerPin());
  if (nycdesk::IsOk(outcome.status)) {
    const std::string ping = "ping";
    const Status written =
        provider->Write(MakeSpan(reinterpret_cast<const std::uint8_t*>(ping.data()), ping.size()));
    char buffer[16] = {0};
    std::size_t got = 0;
    (void)provider->SetTimeout(2000, 2000);
    Status read_status = Status::Timeout;
    for (int attempt = 0; nycdesk::IsOk(written) && attempt < 20 && got == 0; ++attempt) {
      read_status = provider->Read(buffer, sizeof(buffer), &got);
      if (!nycdesk::IsOk(read_status)) {
        break;
      }
    }
    outcome.exchanged.assign(buffer, got);
  }
  provider->Close();
  socket->Close();
  server.Join();
  outcome.server_handshaked = server.handshaked();
  return outcome;
}

// 夹具自检：同一组证书，换**裸 OpenSSL 客户端**看链里真实有几张、第一张是不是叶子。
// 这条存在的理由是本仓库记录过的假绿模式：期望 ChainIncomplete 的用例，在"CA 压根没发"
// 的坏输入上也会绿 —— 那时它证明的其实是别的东西。
int PresentedChainSize(X509* leaf, EVP_PKEY* leaf_key, const std::vector<X509*>& extra_chain,
                       std::uint16_t* port_out) {
  ChainServer server;
  if (!server.Start(leaf, leaf_key, extra_chain)) {
    return -1;
  }
  if (port_out != nullptr) {
    *port_out = server.port();
  }
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  int count = -1;
  if (fd >= 0) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(server.port());
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
      SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
      SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION);
      SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);
      SSL* ssl = SSL_new(ctx);
      SSL_set_fd(ssl, fd);
      if (SSL_connect(ssl) == 1) {
        STACK_OF(X509)* chain = SSL_get_peer_cert_chain(ssl);
        count = chain == nullptr ? 0 : sk_X509_num(chain);
      }
      SSL_free(ssl);
      SSL_CTX_free(ctx);
    }
    ::close(fd);
  }
  server.Join();
  return count;
}

// 真 CA 自签、被 pin，叶子由它签发 → 必须成功，而且 pin 认的必须是**那张 CA**。
// 链序刻意把一张无关的 CA 放在真正的签发者前面：判据只能是签名，不许是 chain[1]。
TEST(tls_openssl_pinned_ca_accepts_leaf_signed_by_its_ca) {
  CertPair ca;
  CertPair unrelated;
  CertPair leaf;
  CHECK(MakeCert("nycd254-ca", nullptr, true, &ca));
  CHECK(MakeCert("nycd254-unrelated-ca", nullptr, true, &unrelated));
  CHECK(MakeCert("nycd254-leaf", &ca, false, &leaf));
  if (!ca || !unrelated || !leaf) {
    return;
  }
  const std::string ca_pin = SpkiPinOf(ca.cert);
  CHECK_EQ(ca_pin.size(), static_cast<std::size_t>(64));
  CHECK(SpkiPinOf(leaf.cert) != ca_pin);
  const PinRunOutcome outcome =
      RunPinnedClientAgainst(leaf.cert, leaf.key, {unrelated.cert, ca.cert}, ca_pin);
  std::fprintf(stdout, "  status=%s peer_pin=%.16s... exchanged=\"%s\"\n",
               nycdesk::StatusName(outcome.status), outcome.peer_pin.c_str(), outcome.exchanged.c_str());
  CHECK_EQ(outcome.status, Status::Ok);
  // 被认下来的是签发者（CA），不是叶子：否则"钉中间 CA"与"钉叶子"就分不出来了。
  CHECK(outcome.peer_pin == ca_pin);
  CHECK(outcome.exchanged == "pong");
  CHECK_EQ(outcome.server_handshaked, 1);

  // 成功路径的 observed_peer_pin 也必须有值（tls.hpp 的契约是「成功与失败都写」，
  // Windows 侧早就是这样）：没有它，TOFU 只能靠用户手抄指纹。走 DialTls 真实入口验一次。
  ChainServer second;
  CHECK(second.Start(leaf.cert, leaf.key, {unrelated.cert, ca.cert}));
  std::string observed;
  std::string version;
  nycdesk::transport::Socket* tls_socket = nullptr;
  const Status dialed =
      DialTls(MakeEndpoint(second.port()), ca_pin, 5000, &tls_socket, &version, PeerPinSubject::kIssuerCA, &observed);
  std::fprintf(stdout, "  dial_tls status=%s version=%s observed=%.16s...\n", nycdesk::StatusName(dialed),
               version.c_str(), observed.c_str());
  CHECK_EQ(dialed, Status::Ok);
  CHECK(observed == ca_pin);
  CHECK(version == "1.3");
  if (tls_socket != nullptr) {
    tls_socket->Close();
    delete tls_socket;
  }
  second.Join();
}

// P0 本体：真 CA 的证书（公开字节，SPKI 与 pin 相符）+ 一张**自签叶子**。
// 旧实现只比 SPKI，于是在 chain[1] 找到真 CA 就放行 —— 这条用例在旧实现上必须是
// Ok（红），修完必须是 ChainIncomplete（身份类，与 Windows 侧的 ChainIncomplete 同口径）。
// 首次信任探测必须观察与正式 DialSignaling 相同的身份对象：中间 CA，而不是叶子。
TEST(tls_openssl_tofu_probe_observes_the_presented_issuer_ca) {
  CertPair ca;
  CertPair unrelated;
  CertPair leaf;
  CHECK(MakeCert("nycd-tofu-ca", nullptr, true, &ca));
  CHECK(MakeCert("nycd-tofu-unrelated-ca", nullptr, true, &unrelated));
  CHECK(MakeCert("nycd-tofu-leaf", &ca, false, &leaf));
  if (!ca || !unrelated || !leaf) {
    return;
  }
  const std::string ca_pin = SpkiPinOf(ca.cert);
  CHECK_EQ(ca_pin.size(), static_cast<std::size_t>(64));
  CHECK(SpkiPinOf(leaf.cert) != ca_pin);

  ChainServer server;
  CHECK(server.Start(leaf.cert, leaf.key, {unrelated.cert, ca.cert}));
  std::string observed;
  std::string version;
  nycdesk::transport::Socket* raw = nullptr;
  const Status status = DialTls(MakeEndpoint(server.port()), {}, 5000, &raw, &version,
                                PeerPinSubject::kIssuerCAObserved, &observed);
  CHECK_EQ(status, Status::Ok);
  CHECK(raw != nullptr);
  CHECK(observed == ca_pin);
  CHECK(version == "1.3");
  if (raw != nullptr) {
    std::unique_ptr<nycdesk::transport::Socket> socket(raw);
    const std::string ping = "ping";
    CHECK_EQ(socket->Send(MakeSpan(reinterpret_cast<const std::uint8_t*>(ping.data()), ping.size())), Status::Ok);
    char reply[8] = {0};
    std::size_t got = 0;
    CHECK_EQ(socket->Recv(reply, sizeof(reply), &got), Status::Ok);
    CHECK(std::string(reply, got) == "pong");
    socket->Close();
  }
  server.Join();
  CHECK_EQ(server.handshaked(), 1);
}

// 只有叶子、没有中间 CA 时，TOFU 探测也必须拒绝：不能把叶子误保存成正式 CA pin。
TEST(tls_openssl_tofu_probe_rejects_missing_issuer_chain) {
  TlsServerIdentity* raw_identity = nullptr;
  TlsServerIdentityOptions options;
  CHECK_EQ(CreateTlsServerIdentity(options, &raw_identity), Status::Ok);
  if (raw_identity == nullptr) {
    return;
  }
  std::unique_ptr<TlsServerIdentity> identity(raw_identity);
  std::uint16_t port = 0;
  const auto listener = MakeListener(&port);
  CHECK(listener != nullptr);
  std::shared_ptr<ServerOutcome> outcome;
  std::thread server([&]() { outcome = RunServerOnce(listener, identity.get(), "pong"); });
  std::string observed;
  nycdesk::transport::Socket* raw = nullptr;
  const Status status = DialTls(MakeEndpoint(port), {}, 5000, &raw, nullptr,
                                PeerPinSubject::kIssuerCAObserved, &observed);
  CHECK_EQ(status, Status::ChainIncomplete);
  CHECK(raw == nullptr);
  CHECK(observed.empty());
  server.join();
}

TEST(tls_openssl_pinned_ca_rejects_self_signed_leaf) {
  CertPair ca;
  CertPair rogue_leaf;  // 自签：自己签发自己
  CHECK(MakeCert("nycd254-real-ca", nullptr, true, &ca));
  CHECK(MakeCert("nycd254-rogue-leaf", nullptr, false, &rogue_leaf));
  if (!ca || !rogue_leaf) {
    return;
  }
  // 夹具自检：这条用例的期望值 ChainIncomplete 与「CA 压根没发」共用同一个状态，
  // 所以必须先证明链里真的有两张证书，否则低下的红色证明不了任何事。
  int presented = 0;
  const int chain_size = PresentedChainSize(rogue_leaf.cert, rogue_leaf.key, {ca.cert}, nullptr);
  presented = chain_size;
  std::fprintf(stdout, "  fixture chain size=%d\n", presented);
  CHECK_EQ(presented, 2);

  const std::string ca_pin = SpkiPinOf(ca.cert);
  const PinRunOutcome outcome = RunPinnedClientAgainst(rogue_leaf.cert, rogue_leaf.key, {ca.cert}, ca_pin);
  std::fprintf(stdout, "  spoof accepted? status=%s (pin 本身是匹配的：%.16s...)\n",
               nycdesk::StatusName(outcome.status), ca_pin.c_str());
  CHECK_EQ(outcome.server_handshaked, 1);  // 握手真的成功了：拒绝发生在身份校验那一层
  CHECK_EQ(outcome.status, Status::ChainIncomplete);
  CHECK(IsTlsIdentityFailure(outcome.status));
  // 没有"被校验的身份"就没有指纹：编一个（例如那张 CA）会让"对方是谁"变成假话。
  CHECK(outcome.peer_pin.empty());
  CHECK(outcome.exchanged.empty());  // 校验失败后不许留下可读写的流
}

// 外来叶子：pin 的 CA 与叶子的签发者不是同一张。
// 两种出示方式都必须失败、都归身份类，且两支的结论分别对应两种处置：
//   * 只带被 pin 的 CA（攻击者的最好一手：pin 匹配、链长也够）→ 找不到签发者，ChainIncomplete；
//   * 连自己的 CA 一起带 → 签发者找到了、pin 不符，PinMismatch（「对面是 X，你配的是 Y」）。
TEST(tls_openssl_pinned_ca_rejects_foreign_leaf) {
  CertPair ca;
  CertPair foreign_ca;
  CertPair foreign_leaf;
  CHECK(MakeCert("nycd254-ca", nullptr, true, &ca));
  CHECK(MakeCert("nycd254-foreign-ca", nullptr, true, &foreign_ca));
  CHECK(MakeCert("nycd254-foreign-leaf", &foreign_ca, false, &foreign_leaf));
  if (!ca || !foreign_ca || !foreign_leaf) {
    return;
  }
  const std::string ca_pin = SpkiPinOf(ca.cert);
  const std::string foreign_pin = SpkiPinOf(foreign_ca.cert);
  CHECK(foreign_pin != ca_pin);

  const PinRunOutcome spoofed =
      RunPinnedClientAgainst(foreign_leaf.cert, foreign_leaf.key, {ca.cert}, ca_pin);
  std::fprintf(stdout, "  no-own-ca: status=%s\n", nycdesk::StatusName(spoofed.status));
  CHECK_EQ(spoofed.server_handshaked, 1);
  CHECK(IsTlsIdentityFailure(spoofed.status));
  CHECK_EQ(spoofed.status, Status::ChainIncomplete);
  CHECK(spoofed.exchanged.empty());

  const PinRunOutcome own_ca =
      RunPinnedClientAgainst(foreign_leaf.cert, foreign_leaf.key, {foreign_ca.cert, ca.cert}, ca_pin);
  std::fprintf(stdout, "  own-ca: status=%s peer_pin=%.16s...\n", nycdesk::StatusName(own_ca.status),
               own_ca.peer_pin.c_str());
  CHECK_EQ(own_ca.server_handshaked, 1);
  CHECK(IsTlsIdentityFailure(own_ca.status));
  // 签发者找得到、pin 不符 → 必须是 PinMismatch，并且报出"对面到底是谁"（外来 CA）。
  CHECK_EQ(own_ca.status, Status::PinMismatch);
  CHECK(own_ca.peer_pin == foreign_pin);
  CHECK(own_ca.exchanged.empty());
}

// ---------------------------------------------------------------------------
// Linux 宿主**发链**（NYCD-254 的第二半）：运维签发的 PKCS#12 里带着中间 CA 时，
// 宿主必须把它随叶子一起发出去，否则钉中间 CA 的主控端会稳定拿到 ChainIncomplete
// （客户端侧算不出签发者）。改前 `LoadPfxIdentity` 把 `PKCS12_parse` 返回的 extra 直接
// 释放，Linux 宿主永远只发叶子 —— Windows 侧（Schannel 带 PFX 的链）没有这个问题。
// ---------------------------------------------------------------------------

// 把「叶子 + 私钥 + 随链 CA」写成一个 PKCS#12，即运维签发身份的形态。
bool WritePfxWithChain(const std::string& path, const CertPair& leaf, const CertPair& ca) {
  STACK_OF(X509)* chain = sk_X509_new_null();
  if (chain == nullptr) {
    return false;
  }
  X509_up_ref(ca.cert);  // PKCS12_create 不增引用计数，栈自己持有一份
  if (sk_X509_push(chain, ca.cert) == 0) {
    sk_X509_pop_free(chain, X509_free);
    return false;
  }
  PKCS12* pfx = PKCS12_create(nullptr, "nycdesk-host", leaf.key, leaf.cert, chain, 0, 0, 0, 0, 0);
  sk_X509_pop_free(chain, X509_free);
  if (pfx == nullptr) {
    return false;
  }
  unsigned char* der = nullptr;
  const int length = i2d_PKCS12(pfx, &der);
  PKCS12_free(pfx);
  if (length <= 0 || der == nullptr) {
    return false;
  }
  FILE* file = std::fopen(path.c_str(), "wb");
  const bool written =
      file != nullptr && std::fwrite(der, 1, static_cast<std::size_t>(length), file) == static_cast<std::size_t>(length);
  if (file != nullptr) {
    std::fclose(file);
  }
  OPENSSL_free(der);
  return written;
}

// 产品服务端身份（这里是从 PFX 读出来的那份）+ 钉中间 CA 的产品客户端。
PinRunOutcome RunPinnedClientAgainstIdentity(TlsServerIdentity* identity, const std::string& pin) {
  PinRunOutcome outcome;
  std::uint16_t port = 0;
  const auto listener = MakeListener(&port);
  if (listener == nullptr) {
    outcome.status = Status::Internal;
    return outcome;
  }
  std::shared_ptr<ServerOutcome> server;
  std::thread thread([&]() { server = RunServerOnce(listener, identity, "pong"); });

  nycdesk::transport::Socket* raw_socket = nullptr;
  const Status dialed = Dial(MakeEndpoint(port), 5000, &raw_socket);
  if (!nycdesk::IsOk(dialed) || raw_socket == nullptr) {
    thread.join();
    outcome.status = nycdesk::IsOk(dialed) ? Status::IoError : dialed;
    return outcome;
  }
  std::unique_ptr<nycdesk::transport::Socket> socket(raw_socket);
  TlsProvider* raw_provider = nullptr;
  if (!nycdesk::IsOk(CreateTlsProvider(&raw_provider)) || raw_provider == nullptr) {
    thread.join();
    outcome.status = Status::Internal;
    return outcome;
  }
  std::unique_ptr<TlsProvider> provider(raw_provider);
  outcome.status = provider->Handshake(socket.get(), "127.0.0.1", pin, PeerPinSubject::kIssuerCA, 5000);
  outcome.peer_pin.assign(provider->PeerPin());
  if (nycdesk::IsOk(outcome.status)) {
    const std::string ping = "ping";
    (void)provider->Write(MakeSpan(reinterpret_cast<const std::uint8_t*>(ping.data()), ping.size()));
    char buffer[16] = {0};
    std::size_t got = 0;
    (void)provider->SetTimeout(2000, 2000);
    for (int attempt = 0; attempt < 20 && got == 0; ++attempt) {
      if (!nycdesk::IsOk(provider->Read(buffer, sizeof(buffer), &got))) {
        break;
      }
    }
    outcome.exchanged.assign(buffer, got);
  }
  provider->Close();
  socket->Close();
  thread.join();
  outcome.server_handshaked = server != nullptr && nycdesk::IsOk(server->handshaked) ? 1 : 0;
  return outcome;
}

// PKCS#12 里带中间 CA 的宿主身份 → 钉中间 CA 的主控端必须能连上（`Ok`），而且认下的
// 身份就是那张 CA。改前这条的连接结果是 ChainIncomplete：宿主只发了叶子。
TEST(tls_openssl_pinned_ca_accepts_pfx_identity_with_chain) {
  CertPair ca;
  CertPair leaf;
  CHECK(MakeCert("nycd254-host-ca", nullptr, true, &ca));
  CHECK(MakeCert("nycd254-host-leaf", &ca, false, &leaf));
  if (!ca || !leaf) {
    return;
  }
  char pattern[] = "/tmp/nycdesk-pfx-chain-XXXXXX";
  const char* created_dir = ::mkdtemp(pattern);
  CHECK(created_dir != nullptr);
  if (created_dir == nullptr) {
    return;
  }
  const std::string directory(created_dir);
  const std::string pfx_path = directory + "/host.pfx";
  CHECK(WritePfxWithChain(pfx_path, leaf, ca));

  TlsServerIdentityOptions options;
  options.pfx_path = pfx_path;
  TlsServerIdentity* raw_identity = nullptr;
  TlsServerIdentityInfo info;
  const Status created = CreateTlsServerIdentity(options, &raw_identity, &info);
  std::fprintf(stdout, "  identity status=%s error=\"%s\"\n", nycdesk::StatusName(created), info.error.c_str());
  CHECK_EQ(created, Status::Ok);
  if (raw_identity != nullptr) {
    std::unique_ptr<TlsServerIdentity> identity(raw_identity);
    // 身份对象自己报的 pin 是**叶子**的（客户端要钉叶子时用它）；这里要钉的是 CA，
    // 所以期望值从夹具里的 CA 算，不从被测身份对象取。
    const std::string ca_pin = SpkiPinOf(ca.cert);
    CHECK(SpkiPinOf(leaf.cert) != ca_pin);
    const PinRunOutcome outcome = RunPinnedClientAgainstIdentity(identity.get(), ca_pin);
    std::fprintf(stdout, "  pinned-ca client: status=%s peer_pin=%.16s... exchanged=\"%s\" host_leak=%s\n",
                 nycdesk::StatusName(outcome.status), outcome.peer_pin.c_str(), outcome.exchanged.c_str(),
                 std::string(identity->SpkiPin()).c_str());
    CHECK_EQ(outcome.server_handshaked, 1);
    CHECK_EQ(outcome.status, Status::Ok);
    CHECK(outcome.peer_pin == ca_pin);
    CHECK(outcome.exchanged == "pong");
  }

  // 收尾：删掉自己建的临时文件与目录（失败路径也要走到）。
  (void)::unlink(pfx_path.c_str());
  (void)::rmdir(directory.c_str());
}


// 建连与握手共用一个预算（NYCD-352 F-05）。
//
// 红证：旧实现把 Deadline 放在 Dial 之后才起算，建连吃掉 400ms 后握手仍拿到整份 600ms，
// 总耗时 ~1000ms；修好之后握手只剩 ~200ms，总耗时 ~600ms。
int g_slow_dial_sleep_ms = 0;
std::uint32_t g_slow_dial_timeout_ms = 0;

Status SlowDial(const Endpoint& endpoint, std::uint32_t timeout_ms,
                nycdesk::transport::Socket** out) {
  g_slow_dial_timeout_ms = timeout_ms;
  std::this_thread::sleep_for(std::chrono::milliseconds(g_slow_dial_sleep_ms));
  return Dial(endpoint, timeout_ms, out);
}

TEST(tls_openssl_dial_time_counts_against_handshake_budget) {
  TlsServerIdentity* raw_identity = nullptr;
  TlsServerIdentityOptions options;
  CHECK_EQ(CreateTlsServerIdentity(options, &raw_identity), Status::Ok);
  if (raw_identity == nullptr) {
    return;
  }
  std::unique_ptr<TlsServerIdentity> identity(raw_identity);
  std::uint16_t port = 0;
  const auto listener = MakeListener(&port);
  CHECK(listener != nullptr);
  CHECK(port != 0);
  // 服务端只 accept TCP、不做 TLS 握手：客户端握手必然等到预算耗尽。
  std::atomic<bool> stop{false};
  std::thread server([&]() {
    nycdesk::transport::Socket* raw = nullptr;
    if (nycdesk::IsOk(listener->Accept(&raw, 5000)) && raw != nullptr) {
      std::unique_ptr<nycdesk::transport::Socket> accepted(raw);
      for (int i = 0; i < 300 && !stop.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }
  });
  const Endpoint endpoint = MakeEndpoint(port);
  g_slow_dial_sleep_ms = 400;
  g_slow_dial_timeout_ms = 0;
  nycdesk::transport::Socket* socket = nullptr;
  const auto started = std::chrono::steady_clock::now();
  const Status status = nycdesk::transport::DialTlsWithDialer(
      endpoint, identity->SpkiPin(), 600, &socket, nullptr, PeerPinSubject::kLeaf, nullptr, &SlowDial);
  const long elapsed = static_cast<long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
          .count());
  stop.store(true);
  server.join();
  std::fprintf(stdout, "  dial+handshake elapsed=%ldms dial_timeout=%ums status=%s\n", elapsed,
               g_slow_dial_timeout_ms, nycdesk::StatusName(status));
  CHECK(socket == nullptr);
  CHECK_EQ(status, Status::Timeout);
  // 总耗时受 600ms 预算约束（旧实现 ~1000ms）；下限只防「根本没等」的假实现。
  CHECK(elapsed >= 550);
  CHECK(elapsed < 850);
  CHECK(g_slow_dial_timeout_ms <= 600);
}

// 设备身份的权限边界（NYCD-352 F-06）：已存在的目录/文件权限过宽时必须收窄到 0700/0600。
TEST(tls_openssl_device_identity_tightens_loose_permissions) {
  char pattern[] = "/tmp/nycdesk-device-perm-XXXXXX";
  const char* created_dir = ::mkdtemp(pattern);
  CHECK(created_dir != nullptr);
  if (created_dir == nullptr) {
    return;
  }
  const std::string directory(created_dir);
  // 模拟手工拷贝/旧版本留下的过宽权限。
  CHECK_EQ(::chmod(directory.c_str(), 0755), 0);
  const auto first = LoadOrCreateDeviceIdentity(directory);
  CHECK_EQ(static_cast<int>(first.status), static_cast<int>(nycdesk::platform::IdentityStatus::kCreated));
  struct stat dir_info;
  CHECK_EQ(::stat(directory.c_str(), &dir_info), 0);
  CHECK_EQ(static_cast<int>(dir_info.st_mode & 0777), 0700);

  const std::string key_path = directory + "/device.key";
  CHECK_EQ(::chmod(key_path.c_str(), 0644), 0);
  const auto second = LoadOrCreateDeviceIdentity(directory);
  CHECK_EQ(static_cast<int>(second.status), static_cast<int>(nycdesk::platform::IdentityStatus::kLoaded));
  CHECK(second.identity.fingerprint_sha256_hex == first.identity.fingerprint_sha256_hex);
  struct stat key_info;
  CHECK_EQ(::stat(key_path.c_str(), &key_info), 0);
  CHECK_EQ(static_cast<int>(key_info.st_mode & 0777), 0600);

  std::string error;
  (void)DeleteDeviceIdentity(directory, &error);
  (void)::rmdir(directory.c_str());
}

// 临时名必须唯一：固定 `.tmp` 被占（残留/攻击者放的目录）时不能挡住身份创建，
// 也不能让并发首建互相截断（NYCD-352 F-06）。
TEST(tls_openssl_device_identity_ignores_occupied_fixed_tmp_path) {
  char pattern[] = "/tmp/nycdesk-device-tmp-XXXXXX";
  const char* created_dir = ::mkdtemp(pattern);
  CHECK(created_dir != nullptr);
  if (created_dir == nullptr) {
    return;
  }
  const std::string directory(created_dir);
  const std::string stale_tmp = directory + "/device.key.tmp";
  CHECK_EQ(::mkdir(stale_tmp.c_str(), 0700), 0);
  const auto created = LoadOrCreateDeviceIdentity(directory);
  CHECK_EQ(static_cast<int>(created.status), static_cast<int>(nycdesk::platform::IdentityStatus::kCreated));
  CHECK_EQ(created.identity.fingerprint_sha256_hex.size(), static_cast<std::size_t>(64));
  std::string error;
  (void)DeleteDeviceIdentity(directory, &error);
  (void)::rmdir(stale_tmp.c_str());
  (void)::rmdir(directory.c_str());
}

}  // namespace
