// 「中继等配对」的预算（COL-248）：由票据寿命决定，而不是拍脑袋的 7 秒。
//
// 现场（2026-12-10 14:14）：宿主等中继配对 7 秒就放弃，主控端 8 秒才到中继 ——
// 一条本来能成的路径被判死。中继自己允许 10 秒配对，票据 60 秒，而「等 7 秒」这个数
// 没有任何一个上游事实支撑它。所以这里在同一张票上把**新旧两种口径**各跑一遍：
//
//   旧：pair_budget_ms = 7000（换事件驱动之前的实际行为）
//   新：expires_at_ms = now + 60s → 预算 = 剩余 − 5s
//
// 对端（假中继）在两种情况下都是**8 秒**才到。判据：旧的必须红（返回 Timeout），
// 新的必须绿（拿到一条可用的流）。这不是"把超时调大"的证据 —— 它是"预算跟着票据走"
// 的证据：第三个用例里票据只剩 3 秒，新口径反而比旧口径**更短**（0 秒）。
//
// 为什么用假中继而不是真中继进程：真中继的 8 秒延迟要靠 sleep 对端，时序不可控；
// 这里用一个回环监听 + 可控延迟，把"对端什么时候到"变成测试数据。
//
// 抖动史（2026-12-19，远端 `native-common-linux` 两次红）：两次都是
// `relay_prelude=failed reason=auth_timeout` —— **不是**预算到得太早。两条腿各起一个假中继
// 线程、共用一个监听，而 `Listener::Accept` 在"另一个 accept 抢先拿走那唯一的就绪连接"时
// 按空轮询语义返回 Timeout；旧夹具把它当成"没人来"直接退出，没被服务的那条腿就在 3 秒后
// 以 auth_timeout 收场。日志里这一行紧贴在 `relay_wait ms=7008 … budget_ms=7000` 旁边，
// 看起来就是"8 毫秒超了预算"，归因于是落到了错的那一层。根因修在夹具里
// （ServeFakeRelay 把 Timeout 当"继续等"直到截止时刻），本用例的判据一个没改。
//
// 这条用例剩下的时序余量（改它之前要知道）：旧口径 7 秒 vs 对端 8 秒，只有 1 秒，而余量的
// 方向是安全的 —— 机器慢只会让对端"更晚到"，旧口径不会因此变绿。会误报的只有一种情况：
// 假中继发出 OK 之后、客户端把预算起点记下来之前，两个线程被调度停住超过 1 秒（那时 8 秒
// 的到达在客户端看来不足 7 秒，旧口径反而拿到 PAIRED）。新口径那条腿的余量是 47 秒，不在
// 这个量级上。预算到点之后的行为另有一条不靠墙钟竞争用例守着（zero_gives_up_without_waiting）。

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "loopback_relay.hpp"
#include "mini_test.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/relay.hpp"

namespace {

using nycdesk::Status;
using nycdesk::StatusName;
using nycdesk::test::FakeRelayPlan;
using nycdesk::test::ServeFakeRelay;
using nycdesk::transport::Endpoint;
using nycdesk::transport::RelayEndpoint;
using nycdesk::transport::Socket;

constexpr std::uint32_t kPeerArrivalMs = 8000;  // 对端在这之后才到（现场是 8 秒）

std::uint64_t NowUnixMs() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

// 假中继的应答形状（实现见 tests/support/loopback_relay.hpp，与重试分类那批共用一个：
// 两份脚手架曾经各写一遍，dup 门禁记的就是那一笔）。
FakeRelayPlan PairingPlan(std::uint32_t delay_ms) {
  FakeRelayPlan plan;
  plan.steps = {{"OK sess-col248\n", delay_ms}, {"PAIRED\n", 3000}};
  plan.accept_timeout_ms = kPeerArrivalMs + 3000;
  return plan;
}

// 预算公式的三条判据（纯函数，不碰网络）。
void TestBudgetFormula() {
  RelayEndpoint endpoint{};
  // 没有票据寿命 → 老口径 7 秒（今天唯一还会走到这条的调用方是单测与没带 expires_at_ms 的旧服务器）。
  CHECK_EQ(nycdesk::transport::RelayPairBudgetMs(endpoint), 7000u);
  // 票据 60 秒 → 55 秒。
  endpoint.expires_at_ms = NowUnixMs() + 60000;
  const std::uint32_t from_ticket = nycdesk::transport::RelayPairBudgetMs(endpoint);
  CHECK(from_ticket > 53000u && from_ticket <= 55000u);
  // 票据只剩 3 秒 → 0（比老口径**更短**：这一刻就没有可等的时间）。
  endpoint.expires_at_ms = NowUnixMs() + 3000;
  CHECK_EQ(nycdesk::transport::RelayPairBudgetMs(endpoint), 0u);
  // 已过期 → 0，而不是负数回绕成一个巨大的预算。
  endpoint.expires_at_ms = NowUnixMs() - 1000;
  CHECK_EQ(nycdesk::transport::RelayPairBudgetMs(endpoint), 0u);
  // 显式口径优先（单测复现旧行为用，生产路径永远留 0）。
  endpoint.expires_at_ms = NowUnixMs() + 60000;
  endpoint.pair_budget_ms = 7000;
  CHECK_EQ(nycdesk::transport::RelayPairBudgetMs(endpoint), 7000u);
}

// 同一张票、同一个 8 秒到达的对端：旧口径红、新口径绿。
void TestOldVersusNewBudget() {
  nycdesk::test::LoopbackListener listener;
  CHECK(listener.Open());
  if (listener.get() == nullptr) {
    return;
  }
  const std::uint64_t expires = NowUnixMs() + 60000;

  RelayEndpoint legacy = nycdesk::test::MakeLoopbackEndpoint(listener.port(), "nrt1.col248.sig", "sess-col248");
  legacy.pair_budget_ms = 7000;  // 换事件驱动之前的实际行为
  RelayEndpoint evented = nycdesk::test::MakeLoopbackEndpoint(listener.port(), "nrt1.col248.sig", "sess-col248");
  evented.expires_at_ms = expires;  // 预算 = 票据剩余 − 5 秒

  Status legacy_status = Status::Ok;
  Status evented_status = Status::Ok;
  Socket* evented_stream = nullptr;
  std::string legacy_reason;
  std::string evented_reason;

  // 两条连接并发等同一个"8 秒后到达"的对端：假中继按连接各自延迟，两条互不影响。
  std::thread first = ServeFakeRelay(listener.get(), PairingPlan(kPeerArrivalMs));
  std::thread legacy_thread([&] {
    Socket* out = nullptr;
    legacy_status = nycdesk::transport::DialRelay(legacy, &out, &legacy_reason);
    if (out != nullptr) {
      out->Close();
      delete out;
    }
  });
  std::thread second = ServeFakeRelay(listener.get(), PairingPlan(kPeerArrivalMs));
  std::thread evented_thread([&] {
    evented_status = nycdesk::transport::DialRelay(evented, &evented_stream, &evented_reason);
  });
  legacy_thread.join();
  evented_thread.join();
  // 先关流再 join：假中继在"对端断开"时提前结束保持，晚关就把这条用例多拖三秒。
  const bool evented_had_stream = evented_stream != nullptr;
  if (evented_stream != nullptr) {
    evented_stream->Close();
    delete evented_stream;
    evented_stream = nullptr;
  }
  first.join();
  second.join();

  // 一行说清两条腿各自看到了什么。三种"红"长得极像（前导没读到 = auth_timeout、预算太短 =
  // pair_timeout、对端没等到 = closed），而它们归因的层次完全不同；只有这一行能当场分开，
  // 否则下一个看日志的人会盯着 relay_wait 的毫秒数猜（2026-12-19 的误判就是这样发生的）。
  std::printf("relay_pair_budget_legs legacy=%s/%s evented=%s/%s\n", StatusName(legacy_status),
              legacy_reason.c_str(), StatusName(evented_status), evented_reason.c_str());
  std::fflush(stdout);

  // 旧口径：7 秒就放弃 —— 对端 8 秒才到，必须判死。
  CHECK(!nycdesk::IsOk(legacy_status));
  CHECK_EQ(legacy_reason, std::string("pair_timeout"));
  // 新口径：同一条 8 秒的等待必须等到。
  CHECK_EQ(evented_status, Status::Ok);
  // 正面判据（"没有坏东西"必须配"好东西存在"）：确实是一条已配对的流。
  // 拿不到流时 evented_status 会是 Timeout，上面的断言已经红；这里只防"返回 Ok 但没有流"。
  CHECK(evented_had_stream);
  // 成功的那条腿不许留下错误原因（DialRelay 只在失败时写它）：既是正面判据，
  // 也是"evented 到底死在哪儿"的诊断入口。
  CHECK_EQ(evented_reason, std::string(""));
}

// 预算到点之后**做了什么**是功能结果，不该只靠上面那条墙钟用例顺带守着。
// 这张票只剩 3 秒 → RelayPairBudgetMs 给 0（公式用例已钉住）→ 一次轮询后就放弃：
// 不等对端、状态是 Timeout（**不是**「票被拒」）、原因写 pair_timeout。
//
// 状态判据只朝"必须超时"这一个方向取：机器再慢也只会更容易超时，不会把这条打红。
// 墙钟那条是**上界**（waited_ms < 1500）：预算 0 的流出必须在一次轮询之后就返回；它区分
// "没等"与"等满了"（对端 5 秒后才到），方向与状态判据相反 —— 极慢的机器会把它打红，
// 那正是"这一拍被调度拖住"的信号，所以不能写成下界，也不能当成精度判据。
void TestZeroBudgetGivesUpWithoutWaiting() {
  nycdesk::test::LoopbackListener listener;
  CHECK(listener.Open());
  if (listener.get() == nullptr) {
    return;
  }
  FakeRelayPlan plan;
  plan.steps = {{"OK sess-col248\n", 5000}, {"PAIRED\n", 0}};  // 对端 5 秒后才到
  plan.accept_timeout_ms = kPeerArrivalMs + 3000;

  std::thread server = ServeFakeRelay(listener.get(), plan);
  RelayEndpoint endpoint =
      nycdesk::test::MakeLoopbackEndpoint(listener.port(), "nrt1.col248.sig", "sess-col248");
  endpoint.expires_at_ms = NowUnixMs() + 3000;  // 剩余不足 5 秒余量 → 预算 0

  Socket* out = nullptr;
  std::string reason;
  const auto began = std::chrono::steady_clock::now();
  const Status status = nycdesk::transport::DialRelay(endpoint, &out, &reason);
  const std::uint64_t waited_ms = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began)
          .count());

  if (out != nullptr) {
    out->Close();
    delete out;
  }
  server.join();

  std::printf("relay_pair_budget_zero status=%s reason=%s waited_ms=%llu\n", StatusName(status),
              reason.c_str(), static_cast<unsigned long long>(waited_ms));
  std::fflush(stdout);
  CHECK_EQ(status, Status::Timeout);
  CHECK_EQ(reason, std::string("pair_timeout"));
  CHECK(waited_ms < 1500);
}

}  // namespace

TEST(relay_pair_budget_formula) { TestBudgetFormula(); }
TEST(relay_pair_budget_old_vs_new_at_8s) { TestOldVersusNewBudget(); }
TEST(relay_pair_budget_zero_gives_up_without_waiting) { TestZeroBudgetGivesUpWithoutWaiting(); }
