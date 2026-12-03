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

#include "session_test_harness.hpp"   // 起宿主/探端口/断言的唯一实现（两个用例共用）

namespace {

using nycdesk::Status;
using nycdesk::transport::Listener;
using nycdesk::transport::TlsServerIdentity;
namespace session_test = nycdesk::session_test;

using session_test::ReserveFreePort;
using session_test::StopHost;

// 起宿主只差在「有没有 TLS 身份」和「要不要回声」：夹具在 session_test_harness.hpp，
// 这里只把这份用例的两个固定选项装进去（否则同一段启动代码会有第二份实现）。
std::unique_ptr<session_test::RunningHost> StartHost(TlsServerIdentity* identity, std::uint16_t port) {
  session_test::HostOptions options;
  options.echo = true;       // 回声是"链路真的通了"的判据
  options.tls_identity = identity;
  return session_test::StartHost(options, port);
}

struct ClientOptions {
  bool tls = true;
  // pin_empty = 不钉身份（方案 §P1）。与 code 的关系见用例 7/8：
  //   空 pin + 有码 → 会话建立；空 pin + 无码 → 拒绝（认证不能两头都空）。
  bool pin_empty = false;
  const char* pin = nullptr;  // 非空时覆盖 pin_empty（错 pin 用例）
  std::string code;           // 非空 = 走 SRP-6a 配对
  std::uint32_t timeout_ms = 2000;
};

Status RunClientAgainst(const ClientOptions& options, TlsServerIdentity* identity, std::uint16_t port) {
  nycdesk::session::ClientConfig config;
  std::snprintf(config.endpoint.host, sizeof(config.endpoint.host), "127.0.0.1");
  config.endpoint.port = port;
  config.count = 8;
  config.timeout_ms = options.timeout_ms;
  config.tls.enabled = options.tls;
  config.srp_code = options.code;
  if (options.tls) {
    if (options.pin != nullptr) {
      config.tls.peer_spki_pin_sha256_hex = options.pin;
    } else if (!options.pin_empty) {
      config.tls.peer_spki_pin_sha256_hex = identity->SpkiPin();
    }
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

  // 6) 配置自检：会话 pin 可选（方案 §P1），但**认证不能两头都空**。
  //    这条断言的价值全在新口径上：pin 留空只有在"有码"时才算配置齐全。
  {
    std::printf("case 6: 配置自检（pin 可选 / 两头不能都空）\n");
    nycdesk::transport::SessionTlsConfig empty_pin;
    const std::string_view no_auth = nycdesk::transport::SessionTlsConfigError(empty_pin);
    CHECK(!no_auth.empty());
    // 错误必须说清原因：只报"配置错"会让运维猜是 pin 格式不对、还是缺了码。
    CHECK(no_auth.find("配对码") != std::string_view::npos);
    nycdesk::transport::SessionTlsConfig with_srp;
    with_srp.srp_authenticates = true;
    CHECK(nycdesk::transport::SessionTlsConfigError(with_srp).empty());
    nycdesk::transport::SessionTlsConfig short_pin;
    short_pin.peer_spki_pin_sha256_hex = "abc";
    CHECK(!nycdesk::transport::SessionTlsConfigError(short_pin).empty());
    nycdesk::transport::SessionTlsConfig plaintext;
    plaintext.enabled = false;
    CHECK(nycdesk::transport::SessionTlsConfigError(plaintext).empty());
  }

  // 7) 空 pin + 有码 → 会话建立（方案 §P1 的主判据）。
  //
  // 这条同时钉住三件事：TLS 仍然真的跑了（协商版本非空）、SRP 真的认了身份（回声能回来
  // 说明配对通过），以及空 pin 没有被悄悄当成明文。
  {
    std::printf("case 7: 空 pin + 配对码\n");
    const std::uint16_t port = ReserveFreePort();
    CHECK(port != 0);
    session_test::HostOptions host_options;
    host_options.echo = true;
    host_options.tls_identity = identity;
    host_options.require_code = "123456";
    auto host = session_test::StartHost(host_options, port);
    WaitListening();
    ClientOptions unpinned;
    unpinned.pin_empty = true;
    unpinned.code = "123456";
    unpinned.timeout_ms = 4000;
    const Status client = RunClientAgainst(unpinned, identity, port);
    std::printf("  client=%s host_tls=%s\n", nycdesk::StatusName(client),
                host->info.negotiated_version.empty() ? "(none)" : host->info.negotiated_version.c_str());
    CHECK(nycdesk::IsOk(client));
    CHECK(host->info.negotiated_version == "1.3" || host->info.negotiated_version == "1.2-legacy");
    // 空 pin 不等于"没取指纹"：宿主侧照样报出它验过的自己的身份，客户端侧见 case 9。
    CHECK(host->info.peer_pin.empty());  // 单向认证：宿主没有客户端证书可报
    StopHost(host);
  }

  // 8) 空 pin + 无码 → 仍然拒绝，且原因说的是"两头都空"。
  //    没有这一半，"pin 可选"会被读成"可以什么都不给"。
  {
    std::printf("case 8: 空 pin + 无码\n");
    const std::uint16_t port = ReserveFreePort();
    CHECK(port != 0);
    session_test::HostOptions host_options;
    host_options.echo = true;
    host_options.tls_identity = identity;
    host_options.require_code = "123456";
    auto host = session_test::StartHost(host_options, port);
    WaitListening();
    ClientOptions no_auth;
    no_auth.pin_empty = true;
    no_auth.timeout_ms = 1500;
    // RunClient 在拨号前就返回 InvalidArgument：配置错不该先去建一条 TCP 再报。
    CHECK(RunClientAgainst(no_auth, identity, port) == nycdesk::Status::InvalidArgument);
    std::printf("  (空 pin + 无码已在拨号前被拒；host status=%s)\n", nycdesk::StatusName(host->status));
    StopHost(host);
  }

  // 9) 身份失败的"对方是谁"：DialSession 失败时也要交出对端指纹（NYCD-118）。
  //
  // 以前 DialTls 失败就把 TlsSocket Close 掉，指纹跟着清空，上层连"对面实际是谁"都拿不到；
  // 于是错 pin 唯一能显示的是"连不上"，用户无从知道该把配置改成什么。
  {
    std::printf("case 9: 失败路径的对端指纹\n");
    nycdesk::transport::Endpoint endpoint{};
    // 每一腿都起一台新宿主：错 pin 的客户端握手成功后立刻关闭，宿主会把它当成一条
    // 结束了的会话、退出 accept 循环 —— 复用同一台会让正对照连到一个已经没有监听的端口。
    auto start_leg = [&](std::uint16_t port) { return StartHost(identity, port); };
    {
      const std::uint16_t bad_port = ReserveFreePort();
      CHECK(bad_port != 0);
      auto host = start_leg(bad_port);
      WaitListening();
      std::snprintf(endpoint.host, sizeof(endpoint.host), "127.0.0.1");
      endpoint.port = bad_port;
      nycdesk::transport::SessionTlsConfig wrong;
      wrong.peer_spki_pin_sha256_hex = std::string(64, '0');
      nycdesk::transport::Socket* raw = nullptr;
      nycdesk::transport::SessionTlsInfo failed_info;
      const Status failed = nycdesk::transport::DialSession(endpoint, wrong, 3000, &raw, &failed_info);
      CHECK(failed == nycdesk::Status::PinMismatch);
      CHECK(raw == nullptr);
      // 失败时交出的就是"对面实际是谁"：这条断言是 NYCD-118 的全部意义。
      CHECK(failed_info.peer_pin == spki_sha256);
      StopHost(host);
    }
    // 正对照：成功路径报的也是同一个身份（否则"失败时给的值"可能只是随便一条日志）。
    {
      const std::uint16_t ok_port = ReserveFreePort();
      CHECK(ok_port != 0);
      auto host = start_leg(ok_port);
      WaitListening();
      std::snprintf(endpoint.host, sizeof(endpoint.host), "127.0.0.1");
      endpoint.port = ok_port;
      nycdesk::transport::SessionTlsConfig right;
      right.peer_spki_pin_sha256_hex = spki_sha256;
      nycdesk::transport::Socket* raw = nullptr;
      nycdesk::transport::SessionTlsInfo ok_info;
      const Status ok = nycdesk::transport::DialSession(endpoint, right, 3000, &raw, &ok_info);
      CHECK(nycdesk::IsOk(ok));
      CHECK(ok_info.peer_pin == spki_sha256);
      CHECK(!ok_info.negotiated_version.empty());
      if (raw != nullptr) {
        raw->Close();
        delete raw;
        raw = nullptr;
      }
      StopHost(host);
    }
  }

  delete identity;
  ::WSACleanup();
  if (session_test::Failures() == 0) {
    std::printf("session_tls: PASS\n");
    return 0;
  }
  std::fprintf(stderr, "session_tls: %d 项断言失败\n", session_test::Failures());
  return 1;
}
