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

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "mini_test.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/relay.hpp"

namespace {

using nycdesk::Status;
using nycdesk::transport::Endpoint;
using nycdesk::transport::Listener;
using nycdesk::transport::RelayEndpoint;
using nycdesk::transport::Socket;

constexpr std::uint32_t kPeerArrivalMs = 8000;  // 对端在这之后才到（现场是 8 秒）

std::uint64_t NowUnixMs() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

// 假中继：读到前导行 → 立刻 `OK`，等 delay_ms → `PAIRED`，然后保持连接。
//
// 保持连接很重要：旧口径失败时必须是被**预算**判死的（返回 Timeout），
// 而不是因为对面把连接关了（那会证明不了"预算在判定"）。
std::thread ServeFakeRelay(Listener* listener, std::uint32_t delay_ms) {
  return std::thread([listener, delay_ms] {
    Socket* raw = nullptr;
    const Status accepted = listener->Accept(&raw, kPeerArrivalMs + 3000);
    if (!nycdesk::IsOk(accepted) || raw == nullptr) {
      return;
    }
    std::unique_ptr<Socket> conn(raw);
    (void)conn->SetTimeout(250, 5000);
    std::uint8_t buffer[512] = {0};
    std::size_t got = 0;
    // 前导行可能分片：读到换行为止。
    std::string line;
    for (int polls = 0; polls < 40; ++polls) {
      const Status read = conn->Recv(buffer, sizeof(buffer), &got);
      if (!nycdesk::IsOk(read)) {
        continue;
      }
      line.append(reinterpret_cast<const char*>(buffer), got);
      if (line.find('\n') != std::string::npos) {
        break;
      }
    }
    const std::string ok = "OK sess-col248\n";
    (void)conn->Send(nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(ok.data()), ok.size()));
    std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
    const std::string paired = "PAIRED\n";
    (void)conn->Send(
        nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(paired.data()), paired.size()));
    // 配对之后这条流就是纯字节：这里什么都不做，让客户端自己决定什么时候关。
    std::this_thread::sleep_for(std::chrono::milliseconds(3000));
    conn->Close();
  });
}

RelayEndpoint MakeEndpoint(std::uint16_t port) {
  RelayEndpoint endpoint{};
  std::strncpy(endpoint.host, "127.0.0.1", sizeof(endpoint.host) - 1);
  endpoint.port = port;
  endpoint.token = "nrt1.col248.sig";
  endpoint.session_id = "sess-col248";
  endpoint.role = "host";
  endpoint.timeout_ms = 3000;
  return endpoint;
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
  Listener* listener = nullptr;
  CHECK_EQ(nycdesk::transport::OpenListener("127.0.0.1", 0, &listener), Status::Ok);
  CHECK(listener != nullptr);
  if (listener == nullptr) {
    return;
  }
  const std::uint16_t port = listener->bound_port();
  const std::uint64_t expires = NowUnixMs() + 60000;

  RelayEndpoint legacy = MakeEndpoint(port);
  legacy.pair_budget_ms = 7000;  // 换事件驱动之前的实际行为
  RelayEndpoint evented = MakeEndpoint(port);
  evented.expires_at_ms = expires;  // 预算 = 票据剩余 − 5 秒

  Status legacy_status = Status::Ok;
  Status evented_status = Status::Ok;
  Socket* evented_stream = nullptr;
  std::string legacy_reason;
  std::string evented_reason;

  // 两条连接并发等同一个"8 秒后到达"的对端：假中继按连接各自延迟，两条互不影响。
  std::thread first = ServeFakeRelay(listener, kPeerArrivalMs);
  std::thread legacy_thread([&] {
    Socket* out = nullptr;
    legacy_status = nycdesk::transport::DialRelay(legacy, &out, &legacy_reason);
    if (out != nullptr) {
      out->Close();
      delete out;
    }
  });
  std::thread second = ServeFakeRelay(listener, kPeerArrivalMs);
  std::thread evented_thread([&] {
    evented_status = nycdesk::transport::DialRelay(evented, &evented_stream, &evented_reason);
  });
  legacy_thread.join();
  evented_thread.join();
  first.join();
  second.join();
  listener->Close();
  delete listener;

  // 旧口径：7 秒就放弃 —— 对端 8 秒才到，必须判死。
  CHECK(!nycdesk::IsOk(legacy_status));
  CHECK_EQ(legacy_reason, std::string("pair_timeout"));
  // 新口径：同一条 8 秒的等待必须等到。
  CHECK_EQ(evented_status, Status::Ok);
  CHECK(evented_stream != nullptr);
  // 正面判据（"没有坏东西"必须配"好东西存在"）：确实是一条已配对的流。
  // 拿不到流时 evented_status 会是 Timeout，上面的断言已经红；这里只防"返回 Ok 但没有流"。
  if (evented_stream != nullptr) {
    evented_stream->Close();
    delete evented_stream;
  }
}

}  // namespace

TEST(relay_pair_budget_formula) { TestBudgetFormula(); }
TEST(relay_pair_budget_old_vs_new_at_8s) { TestOldVersusNewBudget(); }
