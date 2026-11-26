// 会话通道 TLS 的**进程内回环**验收（host_runner + client_runner + 真 Schannel）。
//
// 为什么不用 FakeSocket/FakeProvider：要证的几件事只存在于真握手里 ——
//   1. 错 pin 必须让**客户端**失败（服务端在 TLS 1.3 里可能先完成握手，它无法知道对端随后
//      因 pin 不符而中止；这条差别本身就要写清，不能断言"服务端一定失败"）；
//   2. 一次坏连接之后宿主**继续服务**下一条连接（错 pin / 明文老客户端都不该把被控端带走）；
//   3. 新客户端 × 老宿主（明文）、老客户端 × 新宿主（TLS）这两格的行为是明确的；
//   4. 协商版本由 SessionTlsInfo 出参给出，不靠读日志文本猜。
//
// 每个断言都对应一处"实现错了就会红"的地方：pin 校验若挪到握手之后、accept 循环若在
// 握手失败时 return、或者 TLS 关掉时默认退回明文，对应的 CHECK 都会失败。

#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS

#include <winsock2.h>
#include <windows.h>
#include <winternl.h>

#include <schannel.h>
#include <security.h>
#include <sspi.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/session_tls.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace {

using nycdesk::Status;
using nycdesk::transport::Listener;
using nycdesk::transport::TlsServerIdentity;

int g_failures = 0;

void Check(bool ok, const char* what, int line) {
  if (!ok) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
    ++g_failures;
  }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)

// 端口 0 由内核分配，但 RunHost 不把端口回传（CLI 靠打印读日志）。
// 这里借一次 OpenListener 探端口后立刻释放：同进程紧接着 bind，冲突概率极低，
// 换来的是"测试不解析任何文本输出"。
std::uint16_t ReserveFreePort() {
  Listener* probe = nullptr;
  if (!nycdesk::IsOk(nycdesk::transport::OpenListener("127.0.0.1", 0, &probe)) || probe == nullptr) {
    return 0;
  }
  const std::uint16_t port = probe->bound_port();
  probe->Close();
  delete probe;
  return port;
}

struct RunningHost {
  std::thread thread;
  std::atomic<bool> stop{false};
  nycdesk::transport::SessionTlsInfo info;
  Status status = Status::Internal;
  std::uint16_t port = 0;
};

// 起宿主：TLS 时注入身份，明文时 identity 传 nullptr（= 老宿主口径）。
std::unique_ptr<RunningHost> StartHost(TlsServerIdentity* identity, std::uint16_t port) {
  auto host = std::make_unique<RunningHost>();
  host->port = port;
  nycdesk::session::HostConfig config;
  std::snprintf(config.bind_addr, sizeof(config.bind_addr), "127.0.0.1");
  config.port = port;
  config.echo = true;       // 回声是"链路真的通了"的判据
  config.echo_only = true;  // 自动化绝不注入本机键鼠
  config.print_port = false;
  config.tls_identity = identity;
  config.tls_info = &host->info;
  config.stop_requested = &host->stop;
  RunningHost* raw = host.get();
  raw->thread = std::thread([raw, config]() { raw->status = nycdesk::session::RunHost(config); });
  return host;
}

void StopHost(std::unique_ptr<RunningHost>& host) {
  host->stop.store(true);
  if (host->thread.joinable()) {
    host->thread.join();
  }
}

struct ClientOptions {
  bool tls = true;
  const char* pin = nullptr;  // 空 = 用宿主的真实 pin
  std::uint32_t timeout_ms = 2000;
};

Status RunClientAgainst(const ClientOptions& options, TlsServerIdentity* identity, std::uint16_t port) {
  nycdesk::session::ClientConfig config;
  std::snprintf(config.endpoint.host, sizeof(config.endpoint.host), "127.0.0.1");
  config.endpoint.port = port;
  config.count = 8;
  config.timeout_ms = options.timeout_ms;
  config.tls.enabled = options.tls;
  if (options.tls) {
    config.tls.peer_spki_pin_sha256_hex =
        options.pin != nullptr ? std::string(options.pin) : std::string(identity->SpkiPin());
  }
  return nycdesk::session::RunClient(config);
}

// 等宿主真正开始监听：客户端自己会重拨，但先睡一下能让"坏连接"用例更快收敛。
void WaitListening() { std::this_thread::sleep_for(std::chrono::milliseconds(120)); }

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // 用例之间不许因为崩溃丢日志
  WSADATA wsa{};
  if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    std::fprintf(stderr, "session_tls: WSAStartup 失败\n");
    return 2;
  }

  nycdesk::transport::TlsServerIdentityOptions identity_options;  // 空 pfx = 进程内自签
  TlsServerIdentity* identity = nullptr;
  const Status identity_status = nycdesk::transport::CreateTlsServerIdentity(identity_options, &identity);
  if (!nycdesk::IsOk(identity_status) || identity == nullptr) {
    std::fprintf(stderr,
                 "session_tls: 无法创建一次性自签身份（%s）。需要能写用户密钥容器的会话；"
                 "受限进程会在这里失败\n",
                 nycdesk::StatusName(identity_status));
    ::WSACleanup();
    return 3;
  }
  // 名字用 spki_sha256：打的是公钥哈希（公开量），日志门禁只认标识符，不该被误判成口令。
  const std::string spki_sha256(identity->SpkiPin());
  std::printf("session_tls identity spki_sha256=%s\n", spki_sha256.c_str());
  CHECK(spki_sha256.size() == 64);

  // 1) 正确 pin：一条完整会话（8 条 Input 全部按序回声），且确实是 TLS。
  {
    std::printf("case 1: 正确 pin\n");
    const std::uint16_t port = ReserveFreePort();
    CHECK(port != 0);
    auto host = StartHost(identity, port);
    WaitListening();
    const Status client = RunClientAgainst(ClientOptions{}, identity, port);
    CHECK(nycdesk::IsOk(client));
    // 宿主侧不要求 Ok：客户端收满回声后主动关闭，宿主读到 EOF 并以 IoError 收尾是正常路径
    // （与明文口径一致）。真正要断言的是"握手确实发生、版本确实是 TLS"。
    std::printf("  host status=%s\n", nycdesk::StatusName(host->status));
    // 本机 Schannel 无 1.3 时会协商 1.2-legacy（D-026 的回退路径）；这里断言"确实是 TLS"。
    CHECK(host->info.negotiated_version == "1.3" || host->info.negotiated_version == "1.2-legacy");
    if (host->info.negotiated_version != "1.3") {
      std::printf("session_tls: 本机协商到 %s（Schannel 无 TLS 1.3 的回退路径）\n",
                  host->info.negotiated_version.c_str());
    }
    StopHost(host);
  }

  // 2) 错 pin：客户端必须失败。
  //
  // 这里写清一处 TLS 1.3 的固有差别：服务端通常**先**完成握手，pin 不符是客户端发现的。
  // 所以这一格的行为是"客户端拒绝服务端、随即断开"，而不是"服务端拒绝客户端"
  // ——服务端要能拒绝客户端，得靠 --tls-client-pin 的双向认证（另一条路径）。
  {
    std::printf("case 2: 错 pin\n");
    const std::uint16_t port = ReserveFreePort();
    CHECK(port != 0);
    auto host = StartHost(identity, port);
    WaitListening();
    ClientOptions wrong;
    wrong.pin = "0000000000000000000000000000000000000000000000000000000000000000";
    // 不只是"失败"：必须是可以指名道姓的 PinMismatch，否则 UI 只能报"连接失败"。
    CHECK(RunClientAgainst(wrong, identity, port) == nycdesk::Status::PinMismatch);
    std::printf("  (错 pin 客户端已被拒；host status=%s)\n", nycdesk::StatusName(host->status));
    StopHost(host);
  }

  // 3) 老客户端（明文）× 新宿主：客户端失败，宿主继续服务 TLS 客户端。
  {
    std::printf("case 3: 明文客户端 vs TLS 宿主\n");
    const std::uint16_t port = ReserveFreePort();
    CHECK(port != 0);
    auto host = StartHost(identity, port);
    WaitListening();
    ClientOptions plaintext;
    plaintext.tls = false;
    plaintext.timeout_ms = 1500;
    CHECK(!nycdesk::IsOk(RunClientAgainst(plaintext, identity, port)));
    CHECK(nycdesk::IsOk(RunClientAgainst(ClientOptions{}, identity, port)));
    StopHost(host);
  }

  // 4) 新客户端（TLS）× 老宿主（明文）：客户端必须失败 —— 新版不会因为对端不支持就退回明文。
  {
    std::printf("case 4: TLS 客户端 vs 明文宿主\n");
    const std::uint16_t port = ReserveFreePort();
    CHECK(port != 0);
    auto host = StartHost(nullptr, port);
    WaitListening();
    CHECK(!nycdesk::IsOk(RunClientAgainst(ClientOptions{}, identity, port)));
    StopHost(host);
    // 兼容矩阵的另一半：老宿主的**正常用途**没有被改坏 —— 明文客户端配明文宿主照旧可用。
    const std::uint16_t port2 = ReserveFreePort();
    CHECK(port2 != 0);
    auto old_host = StartHost(nullptr, port2);
    WaitListening();
    ClientOptions plaintext;
    plaintext.tls = false;
    CHECK(nycdesk::IsOk(RunClientAgainst(plaintext, identity, port2)));
    StopHost(old_host);
  }

  // 5) 两端都显式明文：会话成功，且没有任何协商版本。
  {
    std::printf("case 5: 两端明文\n");
    const std::uint16_t port = ReserveFreePort();
    CHECK(port != 0);
    auto host = StartHost(nullptr, port);
    WaitListening();
    ClientOptions plaintext;
    plaintext.tls = false;
    CHECK(nycdesk::IsOk(RunClientAgainst(plaintext, identity, port)));
    CHECK(host->info.negotiated_version.empty());
    StopHost(host);
  }

  // 6) 配置自检：TLS 开着却没有 pin 必须在拨号前被拒（不是"连上再失败"）。
  {
    std::printf("case 6: 配置自检\n");
    nycdesk::transport::SessionTlsConfig empty_pin;
    CHECK(!nycdesk::transport::SessionTlsConfigError(empty_pin).empty());
    nycdesk::transport::SessionTlsConfig short_pin;
    short_pin.peer_spki_pin_sha256_hex = "abc";
    CHECK(!nycdesk::transport::SessionTlsConfigError(short_pin).empty());
    nycdesk::transport::SessionTlsConfig plaintext;
    plaintext.enabled = false;
    CHECK(nycdesk::transport::SessionTlsConfigError(plaintext).empty());
  }

  delete identity;
  ::WSACleanup();
  if (g_failures == 0) {
    std::printf("session_tls: PASS\n");
    return 0;
  }
  std::fprintf(stderr, "session_tls: %d 项断言失败\n", g_failures);
  return 1;
}
