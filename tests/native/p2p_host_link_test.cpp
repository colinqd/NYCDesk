// 「打洞到底有没有真的跑起来」的三段证据（NYCD-164）。
//
// 现场（宿主日志 host-20261207-095030.log）：`session_link=udp_skipped reason=InvalidArgument`
// 与 `relay_grant_skipped reason=InvalidArgument` 以 200ms 节奏成对出现 22 次，而整份日志里
// **没有任何一行** p2p_path=/p2p=punched。所以那 22 对不是"打洞失败"，是信令重连期间两个
// 轮询口把同一个上游状态（signaling::Client 没有 socket/泵）各自翻译成了 InvalidArgument。
//
// 四条用例各自钉一件事：
//   1. offline 的等待必须是 Busy（稍后重试），不是 InvalidArgument（调用方参数错）；
//   2. 把这个回调接进**真 RunHost**，重连窗口里一行错误都不许打；
//   3. 真 RunHost + 真回环 UDP + 假信令，会话必须打出
//      `session_link=udp local=… remote=… rtt_ms=…` —— "这次真的走了 UDP、不是中继"的判据；
//   4. 主控端读同一组键（同一个 FormatSessionLink），不是自己另写一套。
//
// 红的方式（都真跑过，原文见 reports/NYCD-164.md）：
//   * 1/2 在把 signaling_client.cpp 的三处 `return Status::Busy` 改回 main 的
//     `return Status::InvalidArgument` 之后红；
//   * 3 在把 `session_link=` 那一行改回只打 link（main 的原文）之后红。

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "host_log_line.hpp"
#include "mini_test.hpp"
#include "punch_rendezvous.hpp"
#include "session_probe.hpp"
#include "stdout_capture.hpp"

#include "nycdesk/common/status.hpp"
#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/link_info.hpp"
#include "nycdesk/session/p2p_wiring.hpp"
#include "nycdesk/session/srp_handshake.hpp"
#include "nycdesk/signaling/signaling_client.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/udp_socket.hpp"
#include "nycdesk/transport/udp_stream.hpp"

namespace {

using nycdesk::Status;
using nycdesk::session::LinkFacts;
using nycdesk::session::PunchAttempt;
using nycdesk::session::PunchOutcome;
using nycdesk::session::PunchRole;
using nycdesk::session::PunchWiringConfig;
using nycdesk::session::RunPunchExchange;
using nycdesk::transport::UdpAddress;
using nycdesk::transport::UdpSocket;

// 打洞配置：真回环 UDP socket + 共享的信令替身。两端用同一份构造。
PunchWiringConfig LoopbackPunch() {
  PunchWiringConfig punch;
  punch.session_id = "sess-164";
  punch.ticket = 0x164164164ULL;
  // 现场缺陷的复现点：以前这里没有 self_local_host，RunPunchExchange 把本端报成
  // 0.0.0.0 —— 对端拿到一个不可用的 local 候选。同网段本该走的那条路正是这条。
  punch.self_local_host = "127.0.0.1";
  punch.peer_wait_ms = 2500;
  punch.punch.timeout_ms = 2500;
  punch.stun_timeout_ms = 100;
  punch.open_socket = [](std::uint16_t) -> std::unique_ptr<UdpSocket> {
    UdpSocket* raw = nullptr;
    if (!nycdesk::IsOk(nycdesk::transport::OpenUdpSocket("127.0.0.1", 0, &raw))) {
      return nullptr;
    }
    return std::unique_ptr<UdpSocket>(raw);
  };
  return punch;
}

// 轮询捕获文件：宿主在另一个线程里跑，`session_link=` 是它 flush 过的整行。
std::string WaitForLogLine(const std::string& path, const char* needle, std::uint32_t budget_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budget_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    std::ifstream in(path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (text.find(needle) != std::string::npos) {
      return text;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return {};
}

}  // namespace

// 1) 链路不在时，"等推送"是 Busy，不是调用方参数错。
TEST(p2p_host_link_signaling_offline_is_busy) {
  nycdesk::signaling::Client client;  // 从未 Dial：等价于 LinkSupervisor 重连窗口里 Drop 之后
  nycdesk::protocol::SignalingRelay grant{};
  nycdesk::protocol::SignalingPunchOffer offer{};
  const Status relay = client.WaitRelayGrant(&grant, 1);
  const Status punch = client.WaitPunchOffer(&offer, 1);
  std::printf("    offline_wait relay=%s punch=%s\n", nycdesk::StatusName(relay),
              nycdesk::StatusName(punch));
  // 两条同源（同一个 Client 的 socket_/pump_active_），所以它们必须给同一个答案。
  CHECK(relay == Status::Busy);
  CHECK(punch == Status::Busy);
}

// 2) 真 RunHost + 真（未连上的）signaling::Client：重连窗口里不许每 200ms 打一对错误。
TEST(p2p_host_link_offline_poll_is_silent) {
  nycdesk::signaling::Client client;
  auto stop = std::make_shared<std::atomic<bool>>(false);

  nycdesk::session::HostConfig config;
  // 用配对码而不是 allow_unauthenticated：authgate 要求"不认证"的每一处都有白名单理由，
  // 而这两条用例本来就不需要"不认证"——只要宿主肯起监听就行。
  config.require_code = "16416416";
  config.echo_only = true;
  config.stop_requested = stop.get();
  // 轮询次数是"宿主真的在等会话"的证据；没有它，"没有错误行"会被"根本没进循环"满足。
  auto relay_polls = std::make_shared<std::atomic<int>>(0);
  auto punch_polls = std::make_shared<std::atomic<int>>(0);
  config.relay_grant = [&client, relay_polls](nycdesk::transport::RelayEndpoint*) -> Status {
    ++*relay_polls;
    nycdesk::protocol::SignalingRelay grant{};
    return client.WaitRelayGrant(&grant, 1);
  };
  config.udp_punch = [&client, punch_polls](std::unique_ptr<nycdesk::transport::Socket>* out,
                                            std::string* reason, LinkFacts*) -> Status {
    ++*punch_polls;
    nycdesk::protocol::SignalingPunchOffer offer{};
    const Status waited = client.WaitPunchOffer(&offer, 1);
    if (!nycdesk::IsOk(waited)) {
      if (reason != nullptr) {
        *reason = nycdesk::StatusName(waited);
      }
      return waited;
    }
    *out = nullptr;
    return Status::IoError;
  };

  nycdesk::test::StdoutCapture capture(nycdesk::test::TempLogPath("p2p-offline"));
  std::thread host([config]() { (void)nycdesk::session::RunHost(config); });
  // 800ms ≈ 4 个空轮询（kDirectPollMs=200）；main 上这里会产生 4~5 对错误行。
  std::this_thread::sleep_for(std::chrono::milliseconds(800));
  stop->store(true);
  host.join();
  const std::string log = capture.Read();

  const bool ran = nycdesk::test::HasLine(log, "link_armed direct=1");
  std::printf("    offline_poll ran=%d punch_polls=%d relay_polls=%d len=%zu\n", ran ? 1 : 0,
              punch_polls->load(), relay_polls->load(), log.size());
  CHECK(ran);
  // 前提：两个回调都被真的轮询过（800ms / 200ms ≈ 4 次）。否则下面三条会被"没进循环"满足。
  CHECK(punch_polls->load() >= 3);
  CHECK(relay_polls->load() >= 3);
  // 红的时候把原文摆出来：这两行才是"同源"的证据（同一拍、同一理由）。
  if (nycdesk::test::HasLine(log, "udp_skipped")) {
    std::printf("    [red] %s\n", nycdesk::test::LastLine(log, "session_link=udp_skipped").c_str());
  }
  if (nycdesk::test::HasLine(log, "relay_grant_skipped")) {
    std::printf("    [red] %s\n", nycdesk::test::LastLine(log, "relay_grant_skipped").c_str());
  }
  CHECK(!nycdesk::test::HasLine(log, "InvalidArgument"));
  CHECK(!nycdesk::test::HasLine(log, "udp_skipped"));
  CHECK(!nycdesk::test::HasLine(log, "relay_grant_skipped"));
}

// 3) 真 RunHost + 真回环 UDP + 假信令：会话必须落在 UDP 上，并打出地址与 RTT。
TEST(p2p_host_link_udp_session_end_to_end) {
  auto rv = std::make_shared<nycdesk::test::Rendezvous>();
  nycdesk::test::RendezvousExchange host_exchange(rv, 0, "sess-164");
  nycdesk::test::RendezvousExchange client_exchange(rv, 1, "sess-164");
  nycdesk::SteadyClock clock;
  auto stop = std::make_shared<std::atomic<bool>>(false);

  nycdesk::session::HostConfig config;
  // 用配对码而不是 allow_unauthenticated：authgate 要求"不认证"的每一处都有白名单理由，
  // 而这两条用例本来就不需要"不认证"——只要宿主肯起监听就行。
  config.require_code = "16416416";
  config.echo_only = true;
  config.print_port = false;
  config.stop_requested = stop.get();
  // 走的是**生产壳同一个入口**（RunPunchSource）：这一条用例要钉的正是"壳把打洞结果
  // 怎么交给会话"，不是另写一份等价的交接代码。
  config.udp_punch = [&host_exchange, &clock](std::unique_ptr<nycdesk::transport::Socket>* out,
                                              std::string* reason, LinkFacts* facts) -> Status {
    PunchWiringConfig punch = LoopbackPunch();
    return nycdesk::session::RunPunchSource(PunchRole::kHost, host_exchange, punch, clock, out,
                                            reason, facts);
  };

  PunchAttempt client_attempt;
  const std::string path = nycdesk::test::TempLogPath("p2p-udp");
  nycdesk::test::StdoutCapture capture(path);
  std::thread host([config]() { (void)nycdesk::session::RunHost(config); });
  std::thread client([&]() {
    PunchWiringConfig punch = LoopbackPunch();
    client_attempt = RunPunchExchange(PunchRole::kClient, client_exchange, punch, clock, nullptr);
  });

  // 先让客户端把打洞跑完（真 UDP 往返），再等宿主把会话建立那一行打出来。
  client.join();
  (void)WaitForLogLine(path, "session_link=", 8000);
  // 把这场会话真的跑起来：配对码握手也走这条 UDP 可靠流。否则宿主会在 SRP 上等满
  // 超时（慢 10 秒），而"链路能建起来"也少了一半证据。
  bool srp_ok = false;
  std::unique_ptr<nycdesk::transport::Channel> client_channel;
  if (client_attempt.stream != nullptr) {
    client_channel = nycdesk::test::MakeOpenChannel(std::move(client_attempt.stream), clock);
    if (client_channel != nullptr) {
      srp_ok = nycdesk::session::RunClientHandshake(*client_channel, clock, config.require_code, 3000) ==
               nycdesk::session::SrpOutcome::Ok;
      client_channel->Close();
    }
  }
  stop->store(true);
  host.join();
  const std::string log = capture.Read();

  std::printf("    udp_client outcome=%d reason=%s\n", static_cast<int>(client_attempt.outcome),
              client_attempt.reason.c_str());
  CHECK(client_attempt.outcome == PunchOutcome::kPunched);
  CHECK(srp_ok);
  CHECK(nycdesk::test::HasLine(log, "srp_ok method=srp6a"));
  CHECK(!nycdesk::test::HasLine(log, "InvalidArgument"));
  const std::string link = nycdesk::test::LastLine(log, "session_link=");
  std::printf("    session_link=[%s]\n", link.c_str());
  CHECK(link.rfind("session_link=udp ", 0) == 0);
  CHECK(nycdesk::test::HasLine(link, "local=127.0.0.1:"));
  CHECK(nycdesk::test::HasLine(link, "remote=127.0.0.1:"));
  CHECK(nycdesk::test::HasLine(link, "rtt_ms="));
  // 好东西存在：打洞那一级自己也要留证（peer 与 stats），否则"走 UDP"无法归因到打洞。
  // `p2p=punched role=host` 属于宿主壳（native/host/main.cpp），不在 RunHost 里，
  // 所以这里不断言它 —— 判据落在 p2p_path（打洞这一级）与会话级那一行。
  CHECK(nycdesk::test::HasLine(log, "p2p_path=udp_punched"));
}

// 4) 主控端读的是同一组键：RunClient 的 `session_link=` 与宿主同格式（link/local/remote/rtt_ms）。
TEST(p2p_host_link_client_uses_same_fields) {
  // 真的回环 socket 对：打洞回调交出的就是这条流（这一步测"回调给出的事实如何进日志"，
  // 打洞本身由上面那条真 UDP 用例覆盖）。TLS 关掉：MinGW 侧没有 TLS 实现。
  nycdesk::transport::Listener* listener = nullptr;
  CHECK(nycdesk::IsOk(nycdesk::transport::OpenListener("127.0.0.1", 0, &listener)));
  if (listener == nullptr) {
    return;
  }
  nycdesk::transport::Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
  endpoint.port = listener->bound_port();
  nycdesk::transport::Socket* dialed = nullptr;
  CHECK(nycdesk::IsOk(nycdesk::transport::Dial(endpoint, 1000, &dialed)));
  nycdesk::transport::Socket* peer = nullptr;
  CHECK(nycdesk::IsOk(listener->Accept(&peer, 1000)) && peer != nullptr);
  listener->Close();
  delete listener;
  if (dialed == nullptr || peer == nullptr) {
    delete dialed;
    delete peer;
    return;
  }

  nycdesk::session::ClientConfig client;
  std::snprintf(client.endpoint.host, sizeof(client.endpoint.host), "%s", "127.0.0.1");
  client.endpoint.port = 1;  // 打洞成功时不会用到（走的就是回环那条流）
  client.tls.enabled = false;
  client.count = 1;
  client.timeout_ms = 300;  // 对端不回包：本条只读建路那一行，随后超时是预期的
  client.udp_punch = [&dialed](std::unique_ptr<nycdesk::transport::Socket>* out, std::string*,
                               LinkFacts* facts) -> Status {
    *out = std::unique_ptr<nycdesk::transport::Socket>(dialed);
    dialed = nullptr;
    if (facts != nullptr) {
      facts->local = "127.0.0.1:40000";
      facts->remote = "127.0.0.1:40001";
      facts->rtt_ms = 7;
    }
    return Status::Ok;
  };

  nycdesk::test::StdoutCapture capture(nycdesk::test::TempLogPath("p2p-client"));
  const Status ran = nycdesk::session::RunClient(client);
  const std::string log = capture.Read();
  delete peer;

  const std::string link = nycdesk::test::LastLine(log, "session_link=");
  std::printf("    client_ran=%s session_link=[%s]\n", nycdesk::StatusName(ran), link.c_str());
  CHECK(link.rfind("session_link=udp ", 0) == 0);
  CHECK(nycdesk::test::HasLine(link, "local=127.0.0.1:40000"));
  CHECK(nycdesk::test::HasLine(link, "remote=127.0.0.1:40001"));
  CHECK(nycdesk::test::HasLine(link, "rtt_ms=7"));
  CHECK(nycdesk::test::HasLine(log, "path=udp_punched"));
  // NYCD-166：主控端那一行必须自带地址与 RTT，且与宿主 `session_link=` 同一组键。
  // 以前只有 `path=udp_punched session=…`：复核无法证明"这两个地址之间通了"。
  const std::string punched_line = nycdesk::test::LastLine(log, "path=udp_punched");
  std::printf("    client_punched=[%s]\n", punched_line.c_str());
  CHECK(nycdesk::test::HasLine(punched_line, "local=127.0.0.1:40000"));
  CHECK(nycdesk::test::HasLine(punched_line, "remote=127.0.0.1:40001"));
  CHECK(nycdesk::test::HasLine(punched_line, "rtt_ms=7"));
}
