// W1.6b：TLS 记录层回环测试（R-10 pin / R-11 七类用例）。
//
// 为什么必须是**真回环**而不是 FakeSocket：
//   R-11 要证明的是"Schannel 解出来的记录在任意 TCP 切分下都不丢、不串、不越过 deadline"。
//   FakeSocket 只能证明我们自己的缓冲区逻辑，证明不了 DecryptMessage 的 EXTRA/分片行为；
//   真实 TLS 记录必须由真实服务端产生。
//
// 组成：
//   1. 自签服务端证书：CNG 生成 2048 RSA（进程唯一命名容器，析构即删），
//      证书结构用 CryptoAPI 模板编码，签名走 NCryptSignHash —— 不把任何私钥写进仓库。
//   2. Schannel 服务端：只监听 127.0.0.1 的临时端口，握手完成后按脚本发明文并关闭。
//      服务端凭据带 SCH_CRED_DISABLE_RECONNECTS：Schannel 客户端处理不了 TLS 1.3 的
//      post-handshake NewSessionTicket，与信令服务 SessionTicketsDisabled 同口径。
//   3. 分片客户端：`FragmentingSocket` 把底层 TCP 的每次 Recv 限制为 N 字节，
//      从而**确定性**制造"记录头逐字节到达""记录体分片""多记录一次到达"。
//
// 用例（对应 v2 计划 §4.4 第 1–7 项 + R-10）：
//   1. 逐字节读记录头（chunk=1）
//   2. 记录体分片（chunk=3）
//   3. 多 record 粘连：两条记录在同一 TCP 段内到达
//   4. 粘连后第二条记录完整（等价于 SECBUFFER_EXTRA 不明文丢失）
//   5. 接收缓冲小于明文长度（7 字节 cap 读完 4KB）
//   5b. 零长应用数据记录不报错、不吞后续记录
//   5c. 最大记录（16 KiB 明文）配 100 字节 cap 仍按序完整
//   6. 慢发送不重置总 deadline（握手超时必须在预算内返回）
//   7. EOF 与 timeout 可区分
//   8. R-10：pin 不符在握手内部失败，且失败后无可用流
//   9. 协商版本与服务端一致（"握手期 → 应用期"切换由每条用例的首条记录覆盖）
//   10. 底层 SendSome 只收一部分（返回 Busy）时，TLS 记录层不得重发已收下的字节（NYCD-331）
// 第 9 项中的 TLS 1.2-legacy 路径按计划在 1809 实机覆盖（`reports/evidence/p1-e7/...`），
// 本机只断言"协商版本与服务端一致"，不伪造 1.2。

#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS

#include <winsock2.h>
#include <ws2tcpip.h>

#include <windows.h>
#include <winternl.h>

#include <wincrypt.h>
#include <schannel.h>
#include <security.h>
#include <sspi.h>
#include <bcrypt.h>
#include <ncrypt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "forwarding_socket.hpp"

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls_provider.hpp"
#include "nycdesk/transport/tls.hpp"
#include "tls_schannel_server_core.hpp"

#include "win_test_support.hpp"

namespace {

using nycdesk::Status;
using nycdesk::transport::Endpoint;
using nycdesk::transport::Socket;
using nycdesk::transport::TlsProvider;
using nycdesk::transport::TlsSocket;

namespace tls_core = nycdesk::transport::tls_core;


std::uint32_t ElapsedMs(std::chrono::steady_clock::time_point start) {
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count();
  return static_cast<std::uint32_t>(elapsed);
}

// ---------------------------------------------------------------------------
// 1) 服务端身份：证书生成 / 容器 / SPKI pin 都在 tls_schannel_server_core（产品与用例同一份）
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// 2) Schannel 服务端（只用于测试）
// ---------------------------------------------------------------------------

bool ReadExactSocket(SOCKET socket_handle, char* dest, int need) {
  int got = 0;
  while (got < need) {
    const int n = ::recv(socket_handle, dest + got, need - got, 0);
    if (n <= 0) {
      return false;
    }
    got += n;
  }
  return true;
}

// 服务端也按 TLS 记录精确读：握手 token 与紧邻的 Finished/应用数据不能混在一个缓冲区里。
bool ReadRecordSocket(SOCKET socket_handle, std::vector<char>* record) {
  char header[5] = {0};
  if (!ReadExactSocket(socket_handle, header, 5)) {
    return false;
  }
  const std::size_t payload =
      (static_cast<std::size_t>(static_cast<unsigned char>(header[3])) << 8) |
      static_cast<std::size_t>(static_cast<unsigned char>(header[4]));
  record->assign(5 + payload, '\0');
  std::memcpy(record->data(), header, 5);
  if (payload != 0 && !ReadExactSocket(socket_handle, record->data() + 5, static_cast<int>(payload))) {
    return false;
  }
  return true;
}

bool SendAllSocket(SOCKET socket_handle, const char* data, std::size_t size) {
  std::size_t sent = 0;
  while (sent < size) {
    const int n = ::send(socket_handle, data + sent, static_cast<int>(size - sent), 0);
    if (n <= 0) {
      return false;
    }
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

struct ServerScript {
  std::vector<std::string> payloads;  // 依次发送的明文
  bool coalesce{false};               // true：所有记录拼进一次 send（模拟多 record 粘连）
  DWORD delay_before_send_ms{0};      // 每次 send 前延迟（模拟慢发送）
  bool idle_after_handshake{false};   // 握手后不发不关（用于 Timeout）
  bool close_after_send{true};
  // 非空：握手后先解密读取客户端发来的这么多明文字节并逐字节比对（NYCD-331 的写路径用例）。
  std::string expect_client_payload;
};

bool ReadClientPayload(SOCKET client, CtxtHandle* ctx, std::size_t want, std::string* out);

class LoopbackServer {
 public:
  LoopbackServer(PCCERT_CONTEXT cert, ServerScript script) : cert_(cert), script_(std::move(script)) {}

  ~LoopbackServer() { Join(); }

  bool Start() {
    listen_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_ == INVALID_SOCKET) {
      return false;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(listen_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(listen_, 1) != 0) {
      return false;
    }
    int length = sizeof(addr);
    if (::getsockname(listen_, reinterpret_cast<sockaddr*>(&addr), &length) != 0) {
      return false;
    }
    port_ = ::ntohs(addr.sin_port);
    thread_ = std::thread([this] { Run(); });
    return true;
  }

  std::uint16_t port() const { return port_; }

  void Join() {
    if (thread_.joinable()) {
      thread_.join();
    }
    if (listen_ != INVALID_SOCKET) {
      ::closesocket(listen_);
      listen_ = INVALID_SOCKET;
    }
  }

  std::string server_version() const { return server_version_; }

  bool client_payload_ok() const { return client_payload_ok_.load(); }

 private:
  void Run() {
    SOCKET client = ::accept(listen_, nullptr, nullptr);
    if (client == INVALID_SOCKET) {
      return;
    }
    DWORD timeout_ms = 5000;
    (void)::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms),
                       sizeof(timeout_ms));
    (void)::setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms),
                       sizeof(timeout_ms));

    CredHandle cred{};
    // 只禁用 SSL3/1.0/1.1：1.3 与 1.2 都留（与产品服务端同口径）。
    const DWORD disabled =
        static_cast<DWORD>(SP_PROT_SSL3_SERVER | SP_PROT_TLS1_SERVER | SP_PROT_TLS1_1_SERVER);
    const SECURITY_STATUS cred_status = tls_core::AcquireServerCredential(cert_, disabled, &cred);
    if (cred_status != SEC_E_OK) {
      std::fprintf(stderr, "server: AcquireCredentialsHandle 失败 0x%08lX\n",
                   static_cast<unsigned long>(cred_status));
      ::closesocket(client);
      return;
    }
    CtxtHandle ctx{};
    bool have_context = false;
    if (!Handshake(client, &cred, &ctx, &have_context)) {
      if (have_context) {
        (void)::DeleteSecurityContext(&ctx);
      }
      (void)::FreeCredentialsHandle(&cred);
      ::closesocket(client);
      return;
    }

    server_version_ = QueryVersion(&ctx);
    SecPkgContext_StreamSizes sizes{};
    if (::QueryContextAttributesW(&ctx, SECPKG_ATTR_STREAM_SIZES, &sizes) == SEC_E_OK) {
      if (!script_.expect_client_payload.empty()) {
        std::string plain;
        client_payload_ok_ = ReadClientPayload(client, &ctx, script_.expect_client_payload.size(), &plain) &&
                             plain == script_.expect_client_payload;
      }
      if (!script_.idle_after_handshake) {
        SendScript(client, &ctx, sizes);
        if (!script_.close_after_send) {
          // 等客户端关闭（读取直到错误），避免服务端先关造成客户端读到 RST。
          char sink[512];
          while (::recv(client, sink, sizeof(sink), 0) > 0) {
          }
        }
      } else {
        // 保持连接但不发数据：客户端必须得到 Timeout（而不是 IoError/挂死）。
        char sink[64];
        while (::recv(client, sink, sizeof(sink), 0) > 0) {
        }
      }
    }
    (void)::DeleteSecurityContext(&ctx);
    (void)::FreeCredentialsHandle(&cred);
    ::closesocket(client);
  }

  bool Handshake(SOCKET client, CredHandle* cred, CtxtHandle* ctx, bool* have_context) {
    // 握手序列由 tls_core 提供：用例与产品服务端跑的是同一套 SSPI 调用，
    // 这里只换 IO —— 裸 SOCKET 读记录，并在写出前注入延迟（用例 6 的慢发送）。
    tls_core::HandshakeIo io;
    io.read_record = [client](std::vector<char>* record) {
      return ReadRecordSocket(client, record) ? tls_core::IoResult::Ok : tls_core::IoResult::Error;
    };
    io.write_record = [this, client](const char* data, std::size_t size) {
      if (script_.delay_before_send_ms != 0) {
        // 慢发送注入点：握手输出也延迟，才能让"总 deadline 不被重置"真正被测到。
        std::this_thread::sleep_for(std::chrono::milliseconds(script_.delay_before_send_ms));
      }
      return SendAllSocket(client, data, size);
    };
    const DWORD request_flags = ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT | ASC_REQ_CONFIDENTIALITY |
                                ASC_REQ_STREAM | ASC_REQ_EXTENDED_ERROR | ASC_REQ_ALLOCATE_MEMORY;
    return tls_core::RunServerHandshake(cred, ctx, have_context, request_flags, io) ==
           tls_core::HandshakeResult::Ok;
  }

  std::string QueryVersion(CtxtHandle* ctx) {
    SecPkgContext_ConnectionInfo info{};
    if (::QueryContextAttributesW(ctx, SECPKG_ATTR_CONNECTION_INFO, &info) != SEC_E_OK) {
      return std::string();
    }
    if (info.dwProtocol == SP_PROT_TLS1_3_SERVER || info.dwProtocol == SP_PROT_TLS1_3_CLIENT) {
      return "1.3";
    }
    if (info.dwProtocol == SP_PROT_TLS1_2_SERVER || info.dwProtocol == SP_PROT_TLS1_2_CLIENT) {
      return "1.2-legacy";
    }
    return std::string();
  }

  void SendScript(SOCKET client, CtxtHandle* ctx, const SecPkgContext_StreamSizes& sizes) {
    if (script_.delay_before_send_ms != 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(script_.delay_before_send_ms));
    }
    std::vector<char> wire;
    for (const std::string& payload : script_.payloads) {
      AppendRecords(ctx, sizes, payload, &wire);
      if (!script_.coalesce) {
        if (!SendAllSocket(client, wire.data(), wire.size())) {
          return;
        }
        wire.clear();
      }
    }
    if (!wire.empty()) {
      (void)SendAllSocket(client, wire.data(), wire.size());
    }
  }

  static void AppendRecords(CtxtHandle* ctx, const SecPkgContext_StreamSizes& sizes,
                            const std::string& payload, std::vector<char>* wire) {
    std::size_t offset = 0;
    do {
      const std::size_t chunk = std::min<std::size_t>(payload.size() - offset, sizes.cbMaximumMessage);
      std::vector<char> buffer(static_cast<std::size_t>(sizes.cbHeader) + chunk +
                                   static_cast<std::size_t>(sizes.cbTrailer),
                               0);
      if (chunk != 0) {
        std::memcpy(buffer.data() + sizes.cbHeader, payload.data() + offset, chunk);
      }
      SecBuffer buffers[4]{};
      buffers[0].BufferType = SECBUFFER_STREAM_HEADER;
      buffers[0].pvBuffer = buffer.data();
      buffers[0].cbBuffer = sizes.cbHeader;
      buffers[1].BufferType = SECBUFFER_DATA;
      buffers[1].pvBuffer = buffer.data() + sizes.cbHeader;
      buffers[1].cbBuffer = static_cast<unsigned long>(chunk);
      buffers[2].BufferType = SECBUFFER_STREAM_TRAILER;
      buffers[2].pvBuffer = buffer.data() + sizes.cbHeader + chunk;
      buffers[2].cbBuffer = sizes.cbTrailer;
      buffers[3].BufferType = SECBUFFER_EMPTY;
      SecBufferDesc desc{SECBUFFER_VERSION, 4, buffers};
      if (::EncryptMessage(ctx, 0, &desc, 0) != SEC_E_OK) {
        return;
      }
      const std::size_t total = static_cast<std::size_t>(buffers[0].cbBuffer) +
                                static_cast<std::size_t>(buffers[1].cbBuffer) +
                                static_cast<std::size_t>(buffers[2].cbBuffer);
      wire->insert(wire->end(), buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(total));
      offset += chunk;
    } while (offset < payload.size());
  }

  PCCERT_CONTEXT cert_{nullptr};
  ServerScript script_;
  SOCKET listen_{INVALID_SOCKET};
  std::uint16_t port_{0};
  std::thread thread_;
  std::string server_version_;
  std::atomic<bool> client_payload_ok_{false};
};

// ---------------------------------------------------------------------------
// 3) 分片客户端
// ---------------------------------------------------------------------------

// 每次 Recv 最多向底层要 N 字节。chunk=1 就是"逐字节到达"，
// 用来确定性复现记录头/记录体跨 TCP 段的情况（真实网络里这是常态）。
class FragmentingSocket final : public nycdesk::test::ForwardingSocket {
 public:
  FragmentingSocket(Socket* inner, std::size_t chunk)
      : ForwardingSocket(inner), chunk_(chunk) {}

  // 只限制 Recv 的 cap；Send/SendSome 由基类原样转交，写语义不变。
  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    if (chunk_ != 0 && cap > chunk_) {
      cap = chunk_;
    }
    return inner_->Recv(out, cap, got);
  }

 private:
  std::size_t chunk_;
};

struct ClientConnection {
  std::unique_ptr<Socket> raw;  // 真实 TCP（由 TlsSocket 接管）
  std::unique_ptr<TlsSocket> tls;
};

bool ConnectClient(std::uint16_t port, std::size_t fragment_chunk, const std::string& pin,
                   std::uint32_t handshake_timeout_ms, ClientConnection* out, Status* status) {
  Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "127.0.0.1");
  endpoint.port = port;
  Socket* tcp = nullptr;
  Status dial = nycdesk::transport::Dial(endpoint, 3000, &tcp);
  if (!nycdesk::IsOk(dial) || tcp == nullptr) {
    if (status != nullptr) {
      *status = dial;
    }
    return false;
  }
  TlsProvider* provider = nullptr;
  if (!nycdesk::IsOk(nycdesk::transport::CreateTlsProvider(&provider)) || provider == nullptr) {
    tcp->Close();
    delete tcp;
    if (status != nullptr) {
      *status = Status::Internal;
    }
    return false;
  }
  std::unique_ptr<Socket> tcp_owner(tcp);
  if (fragment_chunk != 0) {
    tcp_owner = std::make_unique<FragmentingSocket>(tcp_owner.release(), fragment_chunk);
  }
  auto tls = std::make_unique<TlsSocket>(std::move(tcp_owner), std::unique_ptr<TlsProvider>(provider));
  const Status handshake = tls->Handshake("127.0.0.1", pin, handshake_timeout_ms);
  if (status != nullptr) {
    *status = handshake;
  }
  if (!nycdesk::IsOk(handshake)) {
    tls->Close();
    return false;
  }
  out->tls = std::move(tls);
  return true;
}

std::string ReadExactly(TlsSocket* tls, std::size_t expected, std::size_t cap, bool* ok) {
  std::string received;
  received.reserve(expected);
  std::vector<char> buffer(cap, 0);
  while (received.size() < expected) {
    std::size_t got = 0;
    const Status status = tls->Recv(buffer.data(), buffer.size(), &got);
    if (!nycdesk::IsOk(status) || got == 0) {
      *ok = false;
      return received;
    }
    received.append(buffer.data(), got);
  }
  *ok = true;
  return received;
}

#include "tls_loopback_write_case.hpp"

// ---------------------------------------------------------------------------
// 4) 用例（main 内联，便于共享同一张测试证书）
// ---------------------------------------------------------------------------

}  // namespace

int main() {
  WSADATA wsa{};
  if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    std::fprintf(stderr, "tls_loopback: WSAStartup 失败\n");
    return 2;
  }
  // Schannel 服务端凭据只接受 KEY_PROV_INFO 指向的**持久**容器（实测：临时 CNG 句柄与
  // PKCS12_NO_PERSIST_KEY 的 KEY_CONTEXT 都得到 SEC_E_NO_CREDENTIALS）。
  // 因此建一个按进程号唯一的命名容器，析构时 NCryptDeleteKey 删除，测试不留痕迹。
  tls_core::EphemeralIdentity identity;
  const std::wstring container_name = L"NYCDeskW16b-" + std::to_wstring(::GetCurrentProcessId());
  if (!identity.Create(L"CN=NYCDesk W1.6b Loopback", container_name) || identity.certificate() == nullptr) {
    std::fprintf(stderr,
                 "tls_loopback: 无法生成测试证书（需要能写用户密钥容器；"
                 "本机对该路径下进程可能被禁止，详见 reports/evidence/w1-6b 的说明）\n");
    ::WSACleanup();
    return 3;
  }
  const PCCERT_CONTEXT cert = identity.certificate();
  std::string pin;
  if (!tls_core::SpkiPinHex(cert, &pin)) {
    std::fprintf(stderr, "tls_loopback: pin 计算失败\n");
    ::WSACleanup();
    return 3;
  }

  // TOFU 的无 pin 模式必须仍要求中间 CA 链：自签叶子只能得到 ChainIncomplete，
  // 不能被当成可保存的信令服务器 CA 指纹。Linux/OpenSSL 的配套用例另覆盖完整 CA 链成功路径。
  {
    ServerScript script;
    script.payloads = {"tofu-probe"};
    LoopbackServer server(cert, script);
    CHECK(server.Start());
    Endpoint endpoint{};
    std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
    endpoint.port = server.port();
    Socket* raw_socket = nullptr;
    std::string observed;
    const Status status = nycdesk::transport::DialTls(
        endpoint, {}, 5000, &raw_socket, nullptr, nycdesk::transport::PeerPinSubject::kIssuerCAObserved,
        &observed);
    CHECK(status == Status::ChainIncomplete);
    CHECK(raw_socket == nullptr);
    CHECK(observed.empty());
    server.Join();
  }

  // 1) 逐字节读记录头
  {
    ServerScript script;
    script.payloads = {"header-fragment-ok"};
    LoopbackServer server(cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 1, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      const std::string data = ReadExactly(client.tls.get(), 18, 5, &ok);
      CHECK(ok);
      CHECK(data == "header-fragment-ok");
      client.tls->Close();
    }
    server.Join();
  }

  // 2) 记录体分片
  {
    ServerScript script;
    std::string payload;
    payload.reserve(1000);
    for (int index = 0; index < 1000; ++index) {
      payload.push_back(static_cast<char>('a' + (index % 26)));
    }
    script.payloads = {payload};
    LoopbackServer server(cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 3, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      const std::string data = ReadExactly(client.tls.get(), payload.size(), 64, &ok);
      CHECK(ok);
      CHECK(data == payload);
      client.tls->Close();
    }
    server.Join();
  }

  // 3+4) 多 record 粘连 & 第二条记录完整（等价 SECBUFFER_EXTRA 不丢明文）
  {
    ServerScript script;
    script.payloads = {"first-record", "second-record"};
    script.coalesce = true;
    LoopbackServer server(cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      const std::string data = ReadExactly(client.tls.get(), 25, 256, &ok);
      CHECK(ok);
      CHECK(data == "first-recordsecond-record");
      // 读完两条记录后对端已关闭：下一次读必须是 IoError（不是 Timeout）。
      char extra = 0;
      std::size_t got = 0;
      const Status after = client.tls->Recv(&extra, 1, &got);
      CHECK(after == Status::IoError);
      client.tls->Close();
    }
    server.Join();
  }

  // 5) 接收缓冲小于明文长度
  {
    ServerScript script;
    std::string payload;
    payload.reserve(4096);
    for (int index = 0; index < 4096; ++index) {
      payload.push_back(static_cast<char>('A' + (index % 26)));
    }
    script.payloads = {payload};
    LoopbackServer server(cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      const std::string data = ReadExactly(client.tls.get(), payload.size(), 7, &ok);
      CHECK(ok);
      CHECK(data == payload);
      client.tls->Close();
    }
    server.Join();
  }

  // 5b) 零长应用数据记录：不报错、不丢后续记录
  {
    ServerScript script;
    script.payloads = {"", "after-empty"};
    LoopbackServer server(cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      const std::string data = ReadExactly(client.tls.get(), 11, 3, &ok);
      CHECK(ok);
      CHECK(data == "after-empty");
      client.tls->Close();
    }
    server.Join();
  }

  // 5c) 最大记录（16 KiB 明文）配小接收缓冲：跨越多次 Recv 仍按序完整
  {
    ServerScript script;
    const std::string payload(16 * 1024, 'Z');
    script.payloads = {payload};
    LoopbackServer server(cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      const std::string data = ReadExactly(client.tls.get(), payload.size(), 100, &ok);
      CHECK(ok);
      CHECK(data == payload);
      client.tls->Close();
    }
    server.Join();
  }

  // 6) 慢发送不重置总 deadline
  {
    ServerScript script;
    script.payloads = {"slow"};
    script.delay_before_send_ms = 150;
    LoopbackServer server(cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Ok;
    const auto start = std::chrono::steady_clock::now();
    const bool connected = ConnectClient(server.port(), 0, pin, 100, &client, &status);
    const std::uint32_t elapsed = ElapsedMs(start);
    CHECK(!connected);
    CHECK(status == Status::Timeout);
    // 若每轮重置超时，这里会退化成"等到服务端 150ms 后再继续"，最终握手成功；
    // 断言必须在预算量级内返回（给 CI 留 1s 余量，但不接受无限等待）。
    CHECK(elapsed < 1500);
    server.Join();
  }

  // 7a) 空闲 = Timeout（不是 IoError）
  {
    ServerScript script;
    script.idle_after_handshake = true;
    script.close_after_send = false;
    LoopbackServer server(cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      CHECK(client.tls->SetTimeout(80, 0) == Status::Ok);
      char byte = 0;
      std::size_t got = 0;
      const auto start = std::chrono::steady_clock::now();
      const Status idle = client.tls->Recv(&byte, 1, &got);
      const std::uint32_t elapsed = ElapsedMs(start);
      CHECK(idle == Status::Timeout);
      CHECK(elapsed >= 60);
      CHECK(elapsed < 1000);
      client.tls->Close();
    }
    server.Join();
  }

  // 7b) 对端关闭 = IoError（与 Timeout 可区分）
  {
    ServerScript script;
    script.payloads = {"x"};
    LoopbackServer server(cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      CHECK(ReadExactly(client.tls.get(), 1, 8, &ok) == "x");
      CHECK(ok);
      (void)client.tls->SetTimeout(500, 0);
      char byte = 0;
      std::size_t got = 0;
      CHECK(client.tls->Recv(&byte, 1, &got) == Status::IoError);
      client.tls->Close();
    }
    server.Join();
  }

  // 8) R-10：pin 不符在握手内部失败
  {
    ServerScript script;
    script.payloads = {"never"};
    script.close_after_send = true;
    LoopbackServer server(cert, script);
    CHECK(server.Start());
    const std::string wrong_pin(64, '0');
    ClientConnection client;
    Status status = Status::Ok;
    const auto start = std::chrono::steady_clock::now();
    CHECK(!ConnectClient(server.port(), 0, wrong_pin, 5000, &client, &status));
    const std::uint32_t elapsed = ElapsedMs(start);
    // v1.10：pin 不符有独立状态码，与"链路断了"（IoError）分开——上层要据此报"证书不匹配"。
    CHECK(status == Status::PinMismatch);
    CHECK(elapsed < 5000);
    CHECK(client.tls == nullptr);
    server.Join();
  }

  // 9) 协商版本：客户端与服务端必须一致（1.3 本机；1.2-legacy 由 1809 实机证据覆盖）
  {
    ServerScript script;
    script.payloads = {"version"};
    LoopbackServer server(cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      const std::string client_version(client.tls->negotiated_version());
      CHECK(!client_version.empty());
      bool ok = false;
      (void)ReadExactly(client.tls.get(), 7, 32, &ok);
      client.tls->Close();
      server.Join();
      const std::string server_version = server.server_version();
      CHECK(!server_version.empty());
      CHECK(client_version == server_version);
      std::printf("tls_loopback: negotiated=%s\n", client_version.c_str());
    } else {
      server.Join();
    }
  }

  // 10) 底层 SendSome 只收一部分（返回 Busy）时，TLS 记录层不得重发已收下的字节
  RunPartialSendSomeCase(cert, pin);

  ::WSACleanup();
  if (win_test::Failures() != 0) {
    std::fprintf(stderr, "tls_loopback: FAIL failures=%d\n", win_test::Failures());
    return 1;
  }
  std::printf("tls_loopback: PASS 12/12\n");
  return 0;
}
