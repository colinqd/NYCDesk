// 回环假中继：把「中继回什么」变成测试数据，而不是靠真中继进程。
//
// 为什么抽出来：两批用例各自写过一份「监听 → 接受 → 读一行前导 → 回几行 → 关」的脚手架
// （COL-248 的配对预算、NYCD-252 B5 的重试分类），第二份就是复制粘贴 —— dup 门禁记的正是
// 这一笔，而且两份「读前导」的口径一旦分叉，"到底读到前导了吗"在两个用例里就不是一回事。
//
// 只放夹具：回什么、回几行、回完保持多久全由调用方的 plan 决定。保持连接（hold）是判据的
// 一部分 —— 用例要证明的是「对面回了什么」，而不是「对面把连接关了」。

#ifndef NYCDESK_TESTS_LOOPBACK_RELAY_HPP_
#define NYCDESK_TESTS_LOOPBACK_RELAY_HPP_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace test {

/** 一条应答：把 `line` 发出去，然后保持 `hold_ms` 再走下一步。 */
struct FakeRelayStep {
  std::string line;
  std::uint32_t hold_ms = 0;
};

struct FakeRelayPlan {
  std::vector<FakeRelayStep> steps;
  /** 是否先读一行前导再应答。链路抖动用例连读都不读：连上就关。 */
  bool read_prelude = true;
  /** 接受连接的超时；对端没来就安静退出，不把测试挂在这里。 */
  std::uint32_t accept_timeout_ms = 5000;
};

/** 读到换行为止（前导可能分片）：读到返回 Ok，超时返回 Timeout。 */
inline Status ReadPreludeLine(transport::Socket& conn, std::string* line, int polls = 20) {
  std::uint8_t buffer[256] = {0};
  for (int round = 0; round < polls; ++round) {
    std::size_t got = 0;
    const Status read = conn.Recv(buffer, sizeof(buffer), &got);
    if (!IsOk(read)) {
      continue;
    }
    line->append(reinterpret_cast<const char*>(buffer), got);
    if (line->find('\n') != std::string::npos) {
      return Status::Ok;
    }
  }
  return Status::Timeout;
}

/** 只接受一次连接，按 plan 应答后关掉。返回的线程必须由调用方 join。 */
inline std::thread ServeFakeRelay(transport::Listener* listener, FakeRelayPlan plan) {
  return std::thread([listener, plan] {
    transport::Socket* raw = nullptr;
    if (!IsOk(listener->Accept(&raw, plan.accept_timeout_ms)) || raw == nullptr) {
      return;
    }
    std::unique_ptr<transport::Socket> conn(raw);
    (void)conn->SetTimeout(250, plan.accept_timeout_ms);
    std::string prelude;
    if (plan.read_prelude) {
      (void)ReadPreludeLine(*conn, &prelude);
    }
    for (const FakeRelayStep& step : plan.steps) {
      if (!step.line.empty()) {
        (void)conn->Send(MakeSpan(reinterpret_cast<const std::uint8_t*>(step.line.data()),
                                  step.line.size()));
      }
      if (step.hold_ms > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(step.hold_ms));
      }
    }
    conn->Close();
  });
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_LOOPBACK_RELAY_HPP_
