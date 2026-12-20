// 中继重试的**分类**（F06 / NYCD-252 B5）：只有链路抖动才换票重试。
//
// 病根是 NYCD-34 的同一种病换了个入口：`IsRelayRetryable` 早就写好了白名单（头文件里连理由
// 都写了），但重试循环从来没调用它 —— 票据被中继拒绝（replay / superseded / expired）也会
// 换 4 次票、每次等到超时，用户最终看到的是「连接超时，请重试」。而「票被拒」重试一万次也
// 不会变对：中继对一次性票据的第二次使用一定是 replay。
//
// 这里钉两件事，各用一条可控的假中继：
//   1. 中继回 ERR（票被拒）→ **一次都不重试**、refresh 一次都不调、状态是
//      `RelayTicketRejected`（不是 Timeout）；
//   2. 连上就断（链路抖动）→ 真的重试（refresh 被调用）。
//
// 假中继用回环监听：把「中继回什么」变成测试数据，而不是靠真中继进程。

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "loopback_relay.hpp"
#include "mini_test.hpp"
#include "session_probe.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/relay.hpp"

namespace {

using nycdesk::Status;
using nycdesk::transport::RelayEndpoint;
using nycdesk::transport::RelayRefreshFn;
using nycdesk::transport::RelayRetryPolicy;
using nycdesk::transport::Socket;

RelayRetryPolicy FastPolicy() {
  RelayRetryPolicy policy;
  policy.base_backoff_ms = 5;
  policy.max_backoff_ms = 10;
  policy.max_attempts = 3;
  policy.total_budget_ms = 3000;
  return policy;
}

/** 假中继：读一行前导，回 `ERR <reason>`（中继的拒绝令牌），然后关掉连接。 */
nycdesk::test::FakeRelayPlan RejectionPlan(std::string reason) {
  nycdesk::test::FakeRelayPlan plan;
  plan.steps = {{"ERR " + reason + "\n", 0}};
  return plan;
}

/** 假中继：连上就关（链路抖动），连前导都不读。 */
nycdesk::test::FakeRelayPlan DropPlan() {
  nycdesk::test::FakeRelayPlan plan;
  plan.read_prelude = false;
  return plan;
}

}  // namespace

// 票被中继拒绝：一次都不重试。旧实现里这条会跑满 max_attempts 并返回 Timeout。
TEST(relay_retry_rejected_ticket_is_not_retried) {
  nycdesk::test::LoopbackListener listener;
  CHECK(listener.Open());
  if (listener.get() == nullptr) {
    return;
  }
  std::thread server = nycdesk::test::ServeFakeRelay(listener.get(), RejectionPlan("replay"));

  RelayEndpoint endpoint = nycdesk::test::MakeLoopbackEndpoint(listener.port(), "nrt1.b5.sig", "sess-b5");
  int refresh_calls = 0;
  const RelayRefreshFn refresh = [&refresh_calls](RelayEndpoint*) {
    ++refresh_calls;
    return Status::Ok;
  };
  Socket* out = nullptr;
  std::string reason;
  const Status status = nycdesk::transport::DialRelayWithRefresh(&endpoint, refresh, FastPolicy(), &out, &reason);
  server.join();
  if (out != nullptr) {
    out->Close();
    delete out;
  }

  // 状态要能说清「凭据被拒」，而不是退化成 Timeout（NYCD-34 的病）。
  CHECK_EQ(status, Status::RelayTicketRejected);
  CHECK(out == nullptr);
  CHECK_EQ(refresh_calls, 0);
  CHECK_EQ(reason, std::string("replay"));
}

// 链路抖动（连上就断）：该重试就重试 —— 这条是「白名单不是黑名单」的反向证据，
// 否则把 IsRelayRetryable 改成恒 false 也能让上一条变绿。
TEST(relay_retry_link_jitter_is_retried) {
  nycdesk::test::LoopbackListener listener;
  CHECK(listener.Open());
  if (listener.get() == nullptr) {
    return;
  }
  std::thread server = nycdesk::test::ServeFakeRelay(listener.get(), DropPlan());

  RelayEndpoint endpoint = nycdesk::test::MakeLoopbackEndpoint(listener.port(), "nrt1.b5.sig", "sess-b5");
  std::atomic<int> refresh_calls{0};
  const RelayRefreshFn refresh = [&refresh_calls](RelayEndpoint*) {
    refresh_calls.fetch_add(1);
    return Status::Ok;
  };
  Socket* out = nullptr;
  std::string reason;
  const Status status = nycdesk::transport::DialRelayWithRefresh(&endpoint, refresh, FastPolicy(), &out, &reason);
  server.join();
  if (out != nullptr) {
    out->Close();
    delete out;
  }

  // 真的重试了：refresh 至少被调一次（每次重试前都要换票）。
  CHECK(refresh_calls.load() >= 1);
  // 抖动是白名单里的：最终状态不是「票被拒」。
  CHECK(status != Status::RelayTicketRejected);
  CHECK(status == Status::IoError || status == Status::Timeout);
}

// 夹具的 accept_timeout_ms = 0 必须是「非阻塞试一次」，不是「一次都不试」——与 net.hpp 的
// Accept/Recv 同一条空轮询契约。写反时，任何把预算配成 0 的用例都会表现成「对端没来」，
// 而它们分辨的恰恰就是对端来没来；这条用例让那种写反当场变红。
TEST(relay_fixture_zero_accept_timeout_takes_a_ready_connection) {
  nycdesk::test::LoopbackListener listener;
  CHECK(listener.Open());
  if (listener.get() == nullptr) {
    return;
  }
  // 先拨号，让 backlog 里有一个就绪连接：那一次非阻塞 accept 必须拿到它。
  Socket* client = nullptr;
  CHECK_EQ(nycdesk::transport::Dial(nycdesk::test::LoopbackEndpoint(listener.port()), 2000,
                                    &client),
           Status::Ok);
  if (client == nullptr) {
    return;
  }
  (void)client->SetTimeout(500, 500);

  nycdesk::test::FakeRelayPlan plan;
  plan.read_prelude = false;   // 连上就回，不等前导
  plan.accept_timeout_ms = 0;  // 只允许一次非阻塞 accept
  plan.steps = {{"OK sess-zero\n", 0}};
  std::thread server = nycdesk::test::ServeFakeRelay(listener.get(), plan);

  std::string line;
  const Status read = nycdesk::test::ReadPreludeLine(*client, &line);
  server.join();
  client->Close();
  delete client;

  CHECK_EQ(read, Status::Ok);
  CHECK(line.find("OK sess-zero") != std::string::npos);
}
