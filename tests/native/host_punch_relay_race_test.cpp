// NYCD-170：被控端的打洞与中继必须能**并发**推进。
//
// 现场（NYCD-167 的结论）：跨蜂窝网的候选为了"3 秒内出画面"只能在中继与打洞之间二选一 ——
// 因为被控端的等待循环把打洞当成**一次会阻塞的轮询**调在唯一那条线程上：只要对端提交过
// punch_offer，中继票在打洞预算（≤3 s）跑完之前一次都不会被取。
//
// 四条用例各钉一件事（判据都落在 `session_race` 那一行的数上，不看文案）：
//   1. 打洞预算**进行中**，中继仍在 1 秒内拿到票并建出会话（grant_ms / elapsed_ms）；
//   2. 打洞先成时，那张已经到手的票不会被拨出去（假中继一次连接都没有）；
//   3. 两条腿都失败时的错误归类（udp_skipped / relay_grant_skipped），宿主不退出，
//      打洞腿继续等新的 offer（失败 ≠ 这条腿作废）；
//   4. 直连仍然优先：打洞正在跑时局域网来一条连接，它照样被立刻接住。
//
// 怎么让它红过（原文见 reports/NYCD-170.md）：把 host_runner.cpp 里的 PunchLeg 换回内联调用
// （在等待线程上直接调 config.udp_punch 再取票），用例 1/4 的 grant_ms 从 ~0.4 s 变成 ~3.2 s。

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>

#include "fake_socket.hpp"
#include "host_log_line.hpp"
#include "host_session_harness.hpp"
#include "mini_test.hpp"
#include "session_probe.hpp"
#include "stdout_capture.hpp"

#include "nycdesk/common/status.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/transport/udp_socket.hpp"
#include "nycdesk/transport/udp_stream.hpp"
#include "nycdesk/session/link_info.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/relay.hpp"

namespace {

using nycdesk::Status;
using nycdesk::session::HostConfig;
using nycdesk::session::LinkFacts;
using nycdesk::transport::Listener;
using nycdesk::transport::RelayEndpoint;
using nycdesk::transport::Socket;
using nycdesk::test::FakeLink;
using nycdesk::test::FakeSocket;

constexpr const char* kCode = "17017017";

// 用产品自己的时钟量"这一段跑了多久"：与真实预算同一个来源（SteadyClock），
// 也不引入第二套毫秒换算口径。
std::uint64_t ClockMs(nycdesk::SteadyClock& clock) { return clock.NowUs() / 1000u; }

// 假中继：真 TCP 监听 + 真票据前导。
//
// 为什么必须是真的 socket：这一层要证的是"中继那条腿真的建起来了"，而 DialRelay（前导四段 +
// OK/PAIRED 判定）是产品代码。用一个"永远 Ok"的替身等于把被测对象短路 —— 那正是 CREW
// 记过的"用回显通道证明能力"。
//
// 配对之后**主动断开**（120 ms 后）：本次会话的"客户端"是假中继，它不会跑 SRP，宿主在
// 握手那一拍就会读到断链并结束这次会话 —— 用例因此不必等满 SRP 的 10 秒预算。
class FakeRelay {
 public:
  // 三种应答形状：配上对（OK+PAIRED）、只回 OK（COL-256 要的"宿主正在等配对"那一拍）、
  // 明确拒票（`ERR <reason>`，NYCD-252 B5 要看宿主怎么记这一腿）。
  enum class Mode { OkPair, OkOnly, Reject };

  // pair=false 时只回 `OK`、永远不发 `PAIRED`：COL-256 要的是"宿主正在等配对"这一拍。
  explicit FakeRelay(bool pair = true) : FakeRelay(pair ? Mode::OkPair : Mode::OkOnly, "") {}

  FakeRelay(Mode mode, std::string reject_reason = "")
      : mode_(mode), reject_reason_(std::move(reject_reason)) {
    Listener* listener = nullptr;
    if (nycdesk::IsOk(nycdesk::transport::OpenListener("127.0.0.1", 0, &listener))) {
      listener_ = listener;
    }
    if (listener_ != nullptr) {
      thread_ = std::thread([this] { Serve(); });
    }
  }
  ~FakeRelay() {
    release_.store(true);
    if (thread_.joinable()) {
      thread_.join();
    }
    if (listener_ != nullptr) {
      listener_->Close();
      delete listener_;
      listener_ = nullptr;
    }
  }
  FakeRelay(const FakeRelay&) = delete;
  FakeRelay& operator=(const FakeRelay&) = delete;

  std::uint16_t port() const { return listener_ != nullptr ? listener_->bound_port() : 0; }
  int accepted() const { return accepted_.load(); }
  // 中继真正回过 `ERR <reason>` 的次数：用例据此判断"票被拒"这件事发生过。
  int rejected() const { return rejected_.load(); }
  // 配好对之后由用例放手：宿主在 SRP 里读到断链才会立刻收工（不必等满 10 s 握手预算）。
  void Release() { release_.store(true); }

  // timeout_ms = TCP + 前导那一跳的预算；pair_budget_ms = 等配对的那段（0 = 由票据剩余推导）。
  RelayEndpoint Grant(std::uint32_t pair_budget_ms = 0) const {
    RelayEndpoint grant{};
    std::snprintf(grant.host, sizeof(grant.host), "%s", "127.0.0.1");
    grant.port = port();
    grant.token = "nrt1.nycd170.race";
    grant.session_id = "sess-170";
    grant.role = "host";
    grant.timeout_ms = 5000;
    grant.pair_budget_ms = pair_budget_ms;
    return grant;
  }

 private:
  void Serve() {
    Socket* raw = nullptr;
    if (!nycdesk::IsOk(listener_->Accept(&raw, 3000)) || raw == nullptr) {
      return;
    }
    std::unique_ptr<Socket> socket(raw);
    accepted_.store(accepted_.load() + 1);
    // 必须显式设接收超时：平台 socket 的默认语义不是"阻塞到有数据"，不设的话第一次
    // Recv 就可能空手而回（got==0），于是这条连接在宿主读到回包之前就被我们自己关掉 ——
    // 现象是 `relay_dial=failed phase=read status=IoError`，看起来像"中继挂了"。
    (void)socket->SetTimeout(500, 2000);
    // 前导是**一行**四段（见 FormatRelayPrelude）；读到换行为止。
    std::string prelude;
    char chunk[128];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
    while (prelude.find('\n') == std::string::npos) {
      if (std::chrono::steady_clock::now() > deadline) {
        return;
      }
      std::size_t got = 0;
      const Status read = socket->Recv(chunk, sizeof(chunk), &got);
      if (read == Status::Timeout) {
        continue;
      }
      if (!nycdesk::IsOk(read) || got == 0) {
        return;
      }
      prelude.append(chunk, got);
    }
    std::string reply = "OK sess-170\n";
    if (mode_ == Mode::OkPair) {
      reply += "PAIRED\n";
    } else if (mode_ == Mode::Reject) {
      // 中继的拒绝令牌是 `ERR`（见 server/signaling/internal/relay/relay.go 的 preludeError）。
      reply = "ERR " + reject_reason_ + "\n";
    }
    (void)socket->Send(
        nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(reply.data()), reply.size()));
    if (mode_ == Mode::Reject) {
      rejected_.store(rejected_.load() + 1);
    }
    // 断开由**用例**决定（[Release]），不靠睡够时间：DialRelay 读这两行是 250 ms 一拍的
    // 轮询，定时断开就跟它赛跑，输掉的那次会让 DialRelay 看到 `phase=read status=IoError`
    // —— 那看起来像"中继挂了"，其实是用例自己把线拔了（这条用例因此假红过两次）。
    while (!release_.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    socket->Close();
  }

  Listener* listener_{nullptr};
  std::thread thread_;
  std::atomic<int> accepted_{0};
  std::atomic<bool> release_{false};
  Mode mode_{Mode::OkPair};
  std::string reject_reason_;
  std::atomic<int> rejected_{0};
};

// 一条"空转"的假打洞腿：第一拍说没有对端想打洞，之后就阻塞到被叫停为止。
//
// 3 秒是 PunchConfig::timeout_ms 的真实预算；这里把它换成"等 cancel"而不是真 sleep 3 秒，
// 是为了让用例能直接断言"叫停发生在这段预算里面"（cut_ms < 3000）。
struct BlockingPunch {
  nycdesk::SteadyClock clock;
  std::atomic<int> calls{0};
  std::atomic<bool> in_budget{false};
  std::atomic<bool> cut{false};
  std::atomic<std::uint64_t> cut_ms{0};

  HostConfig::UdpPunchSource Source() {
    return [this](const std::atomic<bool>* cancel, std::unique_ptr<Socket>*,
                  std::string* reason, LinkFacts*) -> Status {
      const int call = calls.fetch_add(1) + 1;
      if (call == 1) {
        return Status::NotFound;  // 这一拍没有对端在打洞（正常的空轮询）
      }
      in_budget.store(true);
      const std::uint64_t began = ClockMs(clock);
      while (ClockMs(clock) - began < 3000) {
        if (cancel != nullptr && cancel->load()) {
          cut.store(true);
          cut_ms.store(ClockMs(clock) - began);
          return Status::Timeout;  // 被叫停：这一局没有结论
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      if (reason != nullptr) {
        *reason = "打洞预算用尽（测试替身）";
      }
      return Status::IoError;
    };
  }
};

std::string RaceLine(const std::string& log) {
  return nycdesk::test::LastLine(log, "session_race ");
}

// 断言里反复出现同一组长 token；绑一次也让"查的是哪份日志"只写一遍。
bool Mentions(const std::string& log, const char* needle) {
  return nycdesk::test::HasLine(log, needle);
}

}  // namespace

// 1) 打洞预算进行中，中继照样在 1 秒内拿到票并建成会话。
TEST(host_punch_relay_race_relay_wins_inside_punch_budget) {
  FakeRelay relay;
  CHECK(relay.port() != 0);
  auto stop = std::make_shared<std::atomic<bool>>(false);
  BlockingPunch punch;
  auto granted_once = std::make_shared<std::atomic<bool>>(false);

  HostConfig config = nycdesk::test::WaitingHostConfig(kCode, stop.get());
  config.print_port = false;
  config.udp_punch = punch.Source();
  // 票**只在打洞已经开跑之后**才发：这条用例要证的正是"打洞占着预算时中继拿得到票"。
  // 打洞还没跑起来就发票，等于把被测的那一段绕开。
  config.relay_grant = [&relay, &punch, granted_once](RelayEndpoint* out) -> Status {
    if (!punch.in_budget.load()) {
      return Status::Timeout;
    }
    if (granted_once->exchange(true)) {
      return Status::Timeout;
    }
    *out = relay.Grant();
    return Status::Ok;
  };

  // 看到"中继那条腿真的建成会话"再放手：在此之前断开就等于把被测的那一段掐掉。
  const std::string log = nycdesk::test::RunHostWhile(
      config, "nycd170-relay-first", [&](const std::string& path) {
        (void)nycdesk::test::WaitForLogLine(path, "session_link=relay ", 2000);
        relay.Release();
        stop->store(true);
      });
  const std::string race = RaceLine(log);
  std::printf("    punch_in_budget=%d cut=%d cut_ms=%llu\n", punch.in_budget.load() ? 1 : 0,
              punch.cut.load() ? 1 : 0,
              static_cast<unsigned long long>(punch.cut_ms.load()));
  std::printf("    race=[%s]\n", race.c_str());

  const std::uint64_t grant_ms = nycdesk::test::Field(race, "grant_ms", 99999);
  const std:: uint64_t elapsed_ms = nycdesk::test::Field(race, "elapsed_ms", 99999);
  // 前提：打洞真的在跑（否则"中继很快"会被"根本没打洞"满足）。
  CHECK(punch.in_budget.load());
  CHECK(punch.calls.load() >= 2);
  CHECK(Mentions(race, "winner=relay"));
  CHECK(Mentions(race, "relay=ok"));
  CHECK(Mentions(log, "session_link=relay "));
  // 判据：票在 1 秒内到手，整次建链也在 1 秒内 —— 而打洞那条腿此时还在预算里。
  CHECK(grant_ms < 1000);
  CHECK(elapsed_ms < 1000);
  // 打洞腿是**在跑的时候**被叫停的（不是"等它跑完再看结果"）。
  CHECK(punch.cut.load());
  CHECK(punch.cut_ms.load() < 3000);
}

// 2) 打洞先成：那张已经到手的票不会被拨出去（先成的先用，中继干净收掉）。
TEST(host_punch_relay_race_punch_wins_never_dials_relay) {
  FakeRelay relay;
  CHECK(relay.port() != 0);
  auto stop = std::make_shared<std::atomic<bool>>(false);
  FakeLink link;
  link.b_open = false;  // 打洞流没有对端：宿主一读就断，用例不必等 SRP 预算
  auto punched = std::make_shared<std::unique_ptr<Socket>>(
      std::make_unique<FakeSocket>(&link, true));
  auto awake = std::make_shared<std::atomic<bool>>(false);
  auto punch_calls = std::make_shared<std::atomic<int>>(0);

  HostConfig config = nycdesk::test::WaitingHostConfig(kCode, stop.get());
  config.print_port = false;
  config.relay_grant = [&relay, awake](RelayEndpoint* out) -> Status {
    // 票在手上停留 60 ms：打洞腿正好在这段窗口里打成，于是"取到票之后、拨之前"那一眼
    // 必须把赢家判给打洞（先成的先用）。
    awake->store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    *out = relay.Grant();
    return Status::Ok;
  };
  config.udp_punch = [awake, punched, punch_calls](const std::atomic<bool>* cancel,
                                                   std::unique_ptr<Socket>* out, std::string*,
                                                   LinkFacts* facts) -> Status {
    ++*punch_calls;
    while (!awake->load()) {
      if (cancel != nullptr && cancel->load()) {
        return Status::Timeout;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    *out = std::move(*punched);
    if (facts != nullptr) {
      facts->local = "127.0.0.1:40000";
      facts->remote = "127.0.0.1:40001";
      facts->rtt_ms = 9;
    }
    return Status::Ok;
  };

  const std::string log = nycdesk::test::RunHostForMs(config, "nycd170-punch-first", 1200, stop.get());
  const std::string race = RaceLine(log);
  std::printf("    relay_accepted=%d race=[%s]\n", relay.accepted(), race.c_str());

  CHECK(Mentions(race, "winner=udp"));
  CHECK(Mentions(race, "punch=ok"));
  // 票确实到手过（否则"没拨中继"会被"根本没有票"满足 —— 那是"没有坏东西"没有配
  // "好东西存在"的断言，CREW 明令禁止）。
  CHECK(Mentions(race, "relay=granted"));
  // 判据：票到手了，但中继一次连接都没有被拨出去。
  CHECK_EQ(relay.accepted(), 0);
  const std::string link_line = nycdesk::test::LastLine(log, "session_link=");
  std::printf("    link=[%s]\n", link_line.c_str());
  CHECK(link_line.rfind("session_link=udp ", 0) == 0);
}

// 3) 两条腿都失败：归类分得开，宿主不退出，打洞腿继续等新的 offer。
TEST(host_punch_relay_race_both_fail_keeps_classification) {
  auto stop = std::make_shared<std::atomic<bool>>(false);
  auto punch_calls = std::make_shared<std::atomic<int>>(0);
  auto grant_calls = std::make_shared<std::atomic<int>>(0);

  HostConfig config = nycdesk::test::WaitingHostConfig(kCode, stop.get());
  config.print_port = false;
  config.udp_punch = [punch_calls](const std::atomic<bool>*, std::unique_ptr<Socket>*,
                                   std::string* reason, LinkFacts*) -> Status {
    ++*punch_calls;
    if (reason != nullptr) {
      *reason = "对端不支持 UDP 打洞（punch_offer.supports=false）";
    }
    return Status::IoError;  // 打洞这一级失败（它自己已经打过 p2p_path=udp_failed）
  };
  config.relay_grant = [grant_calls](RelayEndpoint*) -> Status {
    // 票本身不可用（过期/字段缺失）：与 Timeout 是两件事 —— 前者有原因，后者只是"还没有"。
    return (grant_calls->fetch_add(1) == 0) ? Status::InvalidArgument : Status::Timeout;
  };

  const std::string log = nycdesk::test::RunHostForMs(config, "nycd170-both-fail", 700, stop.get());
  std::printf("    punch_calls=%d grant_calls=%d\n", punch_calls->load(), grant_calls->load());

  // 两类失败各自留名，且都不是"会话失败"（宿主继续等）。
  CHECK(Mentions(log, "session_link=udp_skipped reason=对端不支持 UDP 打洞"));
  CHECK(Mentions(log, "relay_grant_skipped reason=InvalidArgument"));
  CHECK(!Mentions(log, "session_race "));
  CHECK(!Mentions(log, "session_link=relay "));
  CHECK(!Mentions(log, "session_link=udp "));
  // 打洞腿失败之后**继续**轮询（对端可能在同一次会话里重新提交 punch_offer）：
  // 只调一次就停 = 把"这一次没成"错当成"这个会话不再需要打洞"。
  CHECK(punch_calls->load() >= 2);
  CHECK(grant_calls->load() >= 2);
}

// 4) 直连仍然优先：打洞正在预算里跑，局域网来一条连接照样立刻接住。
TEST(host_punch_relay_race_direct_still_wins) {
  const std::uint16_t port = nycdesk::test::ReserveFreePort();
  CHECK(port != 0);
  auto stop = std::make_shared<std::atomic<bool>>(false);
  BlockingPunch punch;

  HostConfig config = nycdesk::test::WaitingHostConfig(kCode, stop.get());
  config.port = port;  // 直连要拨的那一头：先向内核要一个空闲端口再交给宿主
  config.print_port = false;
  config.udp_punch = punch.Source();
  // 没有中继票：这条用例只比"直连 vs 正在跑的打洞"。

  nycdesk::test::StdoutCapture capture(nycdesk::test::TempLogPath("nycd170-direct"));
  std::thread host([config]() { (void)nycdesk::session::RunHost(config); });
  // 等打洞腿真的进了预算，再从"局域网"拨一条进来。
  const std::uint64_t wait_began = ClockMs(punch.clock);
  while (!punch.in_budget.load() && ClockMs(punch.clock) - wait_began < 2000) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  nycdesk::transport::Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
  endpoint.port = port;
  Socket* dialed = nullptr;
  const Status dialed_status = nycdesk::test::DialWithRetry(endpoint, 1000, &dialed);
  CHECK(nycdesk::IsOk(dialed_status) && dialed != nullptr);
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  stop->store(true);
  host.join();
  if (dialed != nullptr) {
    dialed->Close();
    delete dialed;
  }
  const std::string log = capture.Read();
  const std::string race = RaceLine(log);
  std::printf("    in_budget=%d race=[%s]\n", punch.in_budget.load() ? 1 : 0, race.c_str());

  CHECK(punch.in_budget.load());
  CHECK(Mentions(race, "winner=direct"));
  CHECK(Mentions(log, "session_link=direct "));
  // 直连没有被那条正在跑的打洞腿挡住。
  CHECK(nycdesk::test::Field(race, "elapsed_ms", 99999) < 1000);
}


// 5) 打洞宣布成功、但那条流上一个字节都没有：必须在 3 秒内退回中继，且不许谎报 punch=ok。
//
// 现场（COL-243，2026-12-10 宿主日志 host-20261210-115137.log）：
//   11:52:39.409 p2p_path=udp_punched 打洞成功 peer=192.168.110.217:35828 rounds=1 probe_tx=2 probe_rx=3 ack_rx=1
//   11:52:44.469 relay_prelude=failed reason=pair_timeout role=host     ← 这 5 秒被挡在中继前导里
//   11:52:49.669 session_tls=failed role=host                          ← 打洞通道上的握手又白等了 10 秒
// 也就是说：探测一来一往过了 ≠ 这条流能用。旧实现把它直接交给会话握手（10 秒预算），
// 那段时间里等待线程一次都没有回去看中继票与直连 —— 两条路都死，界面还在转。
//
// 判据：宿主要在 ~3 秒（kPunchedFirstByteMs）内打出 `udp_skipped` 并回到取票；
// 最终会话走中继，且 `session_race` 里打洞那条腿写 rejected（stream 被退掉），不是 ok。
//
// 怎么让它红过：把 host_runner.cpp 里 accept_punched 的准入判据换回"拿到流就直接握手"
// （即旧的 PollPunchLeg）—— 本用例在 WaitingHostConfig 的明文通道下会当场把这条静默流
// 当成会话（winner=udp、零 grant_ms），三条断言全红。
TEST(host_punch_relay_race_silent_punch_falls_back_to_relay) {
  // 假中继要等"打洞通道被退掉"之后再建：它的 accept 只有 3 秒预算，提前建好会在
  // 这段 3 秒等待里自己超时，于是用例会以"中继没人接"失败 —— 那验的是替身，不是产品。
  std::unique_ptr<FakeRelay> relay;
  auto stop = std::make_shared<std::atomic<bool>>(false);
  auto granted = std::make_shared<std::atomic<bool>>(false);
  auto served = std::make_shared<std::atomic<bool>>(false);
  nycdesk::SteadyClock stream_clock;

  nycdesk::session::HostConfig config = nycdesk::test::WaitingHostConfig(kCode, stop.get());
  config.print_port = false;
  // 一条用例声明一个预算（9s → 打洞 3s / 握手 3s / 首字节 6s）：本用例要证的是"静默的打洞流
  // 在首字节窗口到期后退掉并回到取票"，窗口必须比"真实的打洞"短，所以不用产品默认值。
  config.budget = nycdesk::session::SessionBudget::FromMs(9000);
  // "打洞成功"交出一条真可靠流，对端是一个不会回任何包的端口：探测那一步已经过去了，
  // 这条流上一个字节都不会有 —— 这正是现场那一跳。
  config.udp_punch = [&stream_clock, served](const std::atomic<bool>*, std::unique_ptr<Socket>* out,
                                             std::string* reason, LinkFacts*) -> Status {
    if (served->exchange(true)) {
      return Status::NotFound;  // 之后没有对端再提交 punch_offer（正常的空轮询）
    }
    nycdesk::transport::UdpSocket* raw = nullptr;
    if (!nycdesk::IsOk(nycdesk::transport::OpenUdpSocket("127.0.0.1", 0, &raw)) || raw == nullptr) {
      if (reason != nullptr) {
        *reason = "测试替身开不出 UDP socket";
      }
      return Status::IoError;
    }
    nycdesk::transport::UdpAddress silent{};
    std::snprintf(silent.host, sizeof(silent.host), "%s", "127.0.0.1");
    silent.port = 9;  // discard 端口：这个替身连一个字节都不会收到
    *out = nycdesk::transport::MakeUdpStreamSocket(
        std::unique_ptr<nycdesk::transport::UdpSocket>(raw), silent, 0x243243ULL,
        nycdesk::transport::UdpStreamConfig{}, stream_clock);
    return Status::Ok;
  };
  // 票只在"打洞通道被退掉"之后才发：这条用例要证的是"退掉之后立刻回到取票这条路上"。
  config.relay_grant = [&relay, &granted](RelayEndpoint* out) -> Status {
    if (!granted->load() || relay == nullptr) {
      return Status::Timeout;
    }
    *out = relay->Grant();
    return Status::Ok;
  };

  const std::string log = nycdesk::test::RunHostWhile(
      config, "col243-silent-punch", [&](const std::string& path) {
        // 等一条**事件**，时限取"整份会话预算"：它必须比首字节窗口宽，否则等的是"退得够快"
        // 而不是"退没退"（用写死的 8000 会随预算变化时变成第二种）。
        const std::string saw_skip = nycdesk::test::WaitForLogLine(
            path, "session_link=udp_skipped reason=打洞通道", config.budget.total_ms);
        CHECK(!saw_skip.empty());
        relay = std::make_unique<FakeRelay>();
        CHECK(relay->port() != 0);
        granted->store(true);
        (void)nycdesk::test::WaitForLogLine(path, "session_link=relay ", 4000);
        relay->Release();
        stop->store(true);
      });
  const std::string race = RaceLine(log);
  std::printf("    race=[%s]\n", race.c_str());

  // 前提：那条"打洞成功"的流真的交出去过（否则"退回中继"会被"根本没打洞"满足）。
  CHECK(served->load());
  // 窗口的数值不写死：它是 SessionBudget::first_byte_ms（= 打洞 + 握手），写死一个数
  // 就等于把两个预算又焊回两处（COL-257 → NYCD-250）。这里只认「因为对端一个字都没来
  // 而退掉」这条判词。
  CHECK(Mentions(log, "session_link=udp_skipped reason=打洞通道 "));
  CHECK(Mentions(log, "内没有收到对端任何字节"));
  CHECK(Mentions(race, "winner=relay"));
  // 判据：打洞那条腿被退掉，不是 ok；而且整段没花满一次握手预算。
  CHECK(Mentions(race, "punch=rejected"));
  // 判据不是"多少毫秒"，而是"没花满一次会话预算就回到取票这条路上"。
  CHECK(nycdesk::test::Field(race, "elapsed_ms", 99999) < config.budget.total_ms);
  // 反向断言：静默的打洞流**没有**被当成一次会话。
  CHECK(!Mentions(log, "session_link=udp "));
}

// ---- COL-256：中继在等配对的这 7 秒里，直连必须照样被接住 ----
//
// 现场（2026-12-11 真机，宿主日志 host-20261211-093056.log 第 231-241 行）：
//   09:45:43.826 relay_grant role=host session=android-…
//   09:45:51.058 relay_prelude=failed reason=pair_timeout role=host   ← 7.23 s
//   09:45:51.094 tls: 服务端握手读记录失败（对端不是 TLS，或已关闭）
// 直连在 `relay_grant` 之后就到过门口，却直到配对超时**之后 36 ms** 才被 accept（等配对
// 以前是等待线程上一次阻塞调用）。同一次真机的第一次连接是同一个形状，只是它的直连恰好在
// 超时前一秒才拨进来、ClientHello 还在缓冲区里，于是侥幸成功 —— 所以这个缺陷只在"第二次"
// 露头。
//
// 怎么让它红过：把 host_runner.cpp 的中继那一段换回一次 DialRelay(...)（0.5.10 的写法），
// 用例 6 的 session_link=direct 会晚 7 秒才出现（断言超时），用例 7 也一样。
TEST(host_punch_relay_race_direct_accepted_while_relay_pairs) {
  FakeRelay relay(/*pair=*/false);  // 只回 OK、永不 PAIRED：宿主停在"等配对"那一拍
  CHECK(relay.port() != 0);
  const std::uint16_t port = nycdesk::test::ReserveFreePort();
  CHECK(port != 0);
  auto stop = std::make_shared<std::atomic<bool>>(false);
  auto granted = std::make_shared<std::atomic<bool>>(false);
  auto direct_served = std::make_shared<std::atomic<bool>>(false);
  auto direct_ms = std::make_shared<std::atomic<std::uint64_t>>(0);
  nycdesk::SteadyClock clock;

  HostConfig config = nycdesk::test::WaitingHostConfig(kCode, stop.get());
  config.port = port;
  config.print_port = false;
  config.relay_grant = [&relay, granted](RelayEndpoint* out) -> Status {
    if (granted->exchange(true)) {
      return Status::Timeout;
    }
    // 0 = 由票据推导（没有票据到期时刻就退回老口径 7 s，正是 0.5.10 那一整段阻塞）。
    *out = relay.Grant();
    return Status::Ok;
  };

  const std::string log = nycdesk::test::RunHostWhile(
      config, "col256-relay-wait", [&](const std::string& path) {
        // 等宿主真的拨到中继上：没进"等配对"就拨直连，验的是一个不存在的场景。
        const std::uint64_t began = ClockMs(clock);
        while (relay.accepted() == 0 && ClockMs(clock) - began < 3000) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        nycdesk::transport::Endpoint endpoint{};
        std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
        endpoint.port = port;
        Socket* dialed = nullptr;
        if (nycdesk::IsOk(nycdesk::test::DialWithRetry(endpoint, 1000, &dialed)) && dialed != nullptr) {
          const std::uint64_t dial_began = ClockMs(clock);
          direct_served->store(!nycdesk::test::WaitForLogLine(path, "session_link=direct ", 2000).empty());
          direct_ms->store(ClockMs(clock) - dial_began);
          std::this_thread::sleep_for(std::chrono::milliseconds(200));
          dialed->Close();
          delete dialed;
        }
        stop->store(true);
      });

  std::printf("    relay_accepted=%d served=%d direct_ms=%llu\n", relay.accepted(),
              direct_served->load() ? 1 : 0, static_cast<unsigned long long>(direct_ms->load()));
  // 前提：中继那条腿真的开拨了（否则"直连很快"会被"根本没在等中继"满足）。
  CHECK(relay.accepted() >= 1);
  CHECK(direct_served->load());
  // 判据：从拨进来 到 被接住，远小于中继的配对预算。
  CHECK(direct_ms->load() < 1500);
  CHECK(!Mentions(log, "relay_prelude=pairing_done"));
}

// 等配对超时仍然要留痕，之后直连照样能接（修的是"别挡着直连"，不是"砍掉中继这条腿"）。
TEST(host_punch_relay_race_pair_timeout_reported_then_direct_served) {
  FakeRelay relay(/*pair=*/false);
  CHECK(relay.port() != 0);
  const std::uint16_t port = nycdesk::test::ReserveFreePort();
  CHECK(port != 0);
  auto stop = std::make_shared<std::atomic<bool>>(false);
  auto granted = std::make_shared<std::atomic<bool>>(false);
  auto timed_out = std::make_shared<std::atomic<bool>>(false);
  auto direct_served = std::make_shared<std::atomic<bool>>(false);

  HostConfig config = nycdesk::test::WaitingHostConfig(kCode, stop.get());
  config.port = port;
  config.print_port = false;
  config.relay_grant = [&relay, granted](RelayEndpoint* out) -> Status {
    if (granted->exchange(true)) {
      return Status::Timeout;
    }
    *out = relay.Grant(/*pair_budget_ms=*/600);  // 小预算让这条用例跑得快，语义相同
    return Status::Ok;
  };

  const std::string log = nycdesk::test::RunHostWhile(
      config, "col256-relay-timeout", [&](const std::string& path) {
        timed_out->store(!nycdesk::test::WaitForLogLine(path, "outcome=pair_timeout", 6000).empty());
        nycdesk::transport::Endpoint endpoint{};
        std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
        endpoint.port = port;
        Socket* dialed = nullptr;
        if (nycdesk::IsOk(nycdesk::test::DialWithRetry(endpoint, 1000, &dialed)) && dialed != nullptr) {
          direct_served->store(!nycdesk::test::WaitForLogLine(path, "session_link=direct ", 2000).empty());
          std::this_thread::sleep_for(std::chrono::milliseconds(200));
          dialed->Close();
          delete dialed;
        }
        stop->store(true);
      });

  CHECK(timed_out->load());
  CHECK(direct_served->load());
  CHECK(Mentions(log, "relay_wait role=host"));
  CHECK(Mentions(log, "outcome=pair_timeout"));
  CHECK(Mentions(log, "session_link=direct "));
}

// 6) 中继**明确拒票**：宿主必须记 `relay=rejected`，不许与「票是好的、对端没来」混成
//    `pair_timeout`，也不许拿同一张死票一拍一拍地再拨（NYCD-252 B5 的后续）。
//
// 判据三条，缺一条这条用例就只是"看起来绿"：
//   1. `session_race` 里是 `relay=rejected`（旧实现写的是 pair_timeout）；
//   2. 同一条行里**没有** `relay=pair_timeout` —— 两个结局必须能一眼分开；
//   3. 假中继只被拨了**一次**：票废了就停手，而不是每拍重拨（旧实现会一路拨到会话结束）。
TEST(host_punch_relay_race_rejected_ticket_is_not_pair_timeout) {
  FakeRelay relay(FakeRelay::Mode::Reject, "replay");
  CHECK(relay.port() != 0);
  const std::uint16_t port = nycdesk::test::ReserveFreePort();
  CHECK(port != 0);
  auto stop = std::make_shared<std::atomic<bool>>(false);

  HostConfig config = nycdesk::test::WaitingHostConfig(kCode, stop.get());
  config.port = port;
  config.print_port = false;
  config.relay_grant = [&relay](RelayEndpoint* out) -> Status {
    *out = relay.Grant();
    return Status::Ok;
  };

  nycdesk::test::StdoutCapture capture(nycdesk::test::TempLogPath("nycd252-relay-rejected"));
  std::thread host([config]() { (void)nycdesk::session::RunHost(config); });
  // 先等"中继已经回过 ERR"这件事真的发生，再让直连那条腿赢 —— 否则 session_race 记下的
  // 可能是"还没轮到中继"的那一拍，断言就成了空跑。
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
  while (relay.rejected() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  CHECK(relay.rejected() >= 1);
  // 让出几拍：如果宿主还在拿同一张死票重拨，accepted 会继续涨。
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  const int accepted_after_reject = relay.accepted();
  nycdesk::transport::Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
  endpoint.port = port;
  Socket* dialed = nullptr;
  if (nycdesk::IsOk(nycdesk::test::DialWithRetry(endpoint, 1000, &dialed)) && dialed != nullptr) {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    dialed->Close();
    delete dialed;
  }
  stop->store(true);
  host.join();
  const std::string log = capture.Read();
  const std::string race = RaceLine(log);
  std::printf("    rejected=%d accepted_after_reject=%d race=[%s]\n", relay.rejected(),
              accepted_after_reject, race.c_str());

  CHECK(!race.empty());
  CHECK(Mentions(race, "relay=rejected"));
  CHECK(!Mentions(race, "relay=pair_timeout"));
  // 死票只拨一次：这一条是"停手"的证据，旧实现（每拍重拨）在这条上必然红。
  CHECK_EQ(accepted_after_reject, 1);
}
