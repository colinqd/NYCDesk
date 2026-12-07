// TLS（OpenSSL）套件：握手、pin 校验、版本纪律、双向认证与设备身份。
//
// 口径：断言的是**调用方看到的结果**（Status 与能不能读到字节），不是 OpenSSL 的内部状态。
// 三条必须验到的：
//   1. pin 不符 → PinMismatch（不是 IoError，也不是「连上了再说」）；
//   2. 钉签发 CA 但服务端只发叶子 → ChainIncomplete（**不**退化成钉叶子）；
//   3. 握手成功后两端读到同一段字节，且版本是 1.3。
//
// 身份用例只碰临时目录（mkdtemp），不往用户 HOME 里写任何东西。

#include "mini_test.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/ssl.h>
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

#include "nycdesk/common/status.hpp"
#include "nycdesk/platform/device_identity.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls_provider.hpp"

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
class CappedSendSocket final : public nycdesk::transport::Socket {
 public:
  CappedSendSocket(std::unique_ptr<nycdesk::transport::Socket> inner, std::size_t cap)
      : inner_(std::move(inner)), cap_(cap == 0 ? 1 : cap) {}

  Status Send(ByteSpan data) override {
    std::size_t done = 0;
    while (done < data.size) {
      std::size_t sent = 0;
      const Status status = SendSome(MakeSpan(data.data + done, data.size - done), &sent);
      if (!nycdesk::IsOk(status)) {
        return status;
      }
      if (sent > 0) {
        done += sent;
        continue;
      }
      // 内核一个字节都吞不下：真实调用方这时候会走下一拍，这里等一小会儿再来。
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return Status::Ok;
  }

  Status SendSome(ByteSpan data, std::size_t* sent) override {
    const std::size_t allowed = data.size < cap_ ? data.size : cap_;
    return inner_->SendSome(MakeSpan(data.data, allowed), sent);
  }
  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    return inner_->Recv(out, cap, got);
  }
  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    return inner_->SetTimeout(recv_ms, send_ms);
  }
  void Close() override { inner_->Close(); }

 private:
  std::unique_ptr<nycdesk::transport::Socket> inner_;
  std::size_t cap_;
};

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
      new CappedSendSocket(std::move(plain), kCap));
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

}  // namespace
