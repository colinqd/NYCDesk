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
#include <cstring>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/relay.hpp"

namespace nycdesk {
namespace test {

/**
 * 回环监听：开一个临时端口，析构时关闭。用例不再手写「Open + 判空 + Close + delete」那四行
 * —— 那四行在两个用例集里一字不差地出现过，而少写一句 Release 的代价是端口泄漏到别的用例。
 */
class LoopbackListener {
 public:
  LoopbackListener() = default;
  LoopbackListener(const LoopbackListener&) = delete;
  LoopbackListener& operator=(const LoopbackListener&) = delete;
  ~LoopbackListener() {
    if (listener_ != nullptr) {
      listener_->Close();
      delete listener_;
    }
  }

  bool Open() {
    return IsOk(transport::OpenListener("127.0.0.1", 0, &listener_)) && listener_ != nullptr;
  }
  transport::Listener* get() const { return listener_; }
  std::uint16_t port() const { return listener_ == nullptr ? 0 : listener_->bound_port(); }

 private:
  transport::Listener* listener_ = nullptr;
};

/** 打到那条回环监听上的中继端点（票据/会话 id 由用例给，它们决定假中继的回复内容）。 */
inline transport::RelayEndpoint MakeLoopbackEndpoint(std::uint16_t port, std::string_view token,
                                                     std::string_view session_id,
                                                     std::uint32_t timeout_ms = 3000) {
  transport::RelayEndpoint endpoint{};
  std::strncpy(endpoint.host, "127.0.0.1", sizeof(endpoint.host) - 1);
  endpoint.port = port;
  endpoint.token = std::string(token);
  endpoint.session_id = std::string(session_id);
  endpoint.role = "host";
  endpoint.timeout_ms = timeout_ms;
  return endpoint;
}

/** 一条应答：把 `line` 发出去，然后保持 `hold_ms` 再走下一步。 */
struct FakeRelayStep {
  std::string line;
  std::uint32_t hold_ms = 0;
};

struct FakeRelayPlan {
  std::vector<FakeRelayStep> steps;
  /** 是否先读一行前导再应答。链路抖动用例连读都不读：连上就关。 */
  bool read_prelude = true;
  /** 接受连接的超时；对端没来就安静退出，不把测试挂在这里。
   *  0 = 只做一次**非阻塞** accept 再退出（net.hpp 的空轮询语义），不是「一个都不试」。 */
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

/** 保持 `hold_ms`，但**对端先断开就提前结束**：等一个已经走掉的连接没有任何可观察的东西，
 *  而它会拖长每一个用例（旧写法里 8 秒的等待即便对端 7 秒就失败也照样陪跑到 11 秒）。 */
inline void HoldConnected(transport::Socket& conn, std::uint32_t hold_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(hold_ms);
  std::uint8_t sink[64];
  while (std::chrono::steady_clock::now() < deadline) {
    std::size_t got = 0;
    const Status read = conn.Recv(sink, sizeof(sink), &got);
    if (read == Status::IoError) {
      return;  // 对端关了：保持失去意义
    }
    // Timeout（对端还在、只是没说话）与 Ok（对端发了字节）都继续等到 hold 到点。
  }
}

/** 只接受一次连接，按 plan 应答后关掉。返回的线程必须由调用方 join。
 *
 *  Accept 的 `Timeout` 有两种含义（见 net_socket.cpp 的 Accept）：真的没人连，或**另一个
 *  accept 抢先拿走了那唯一的就绪连接**。第二种绝不能当成「没人来」直接退出 —— 一个监听上
 *  可以起多个 serve 线程（配对预算用例就是两条腿各一个），退出的那个会让对应客户端一直等
 *  `OK`，3 秒后以 `auth_timeout` 收场；而它看起来像是「预算太短」，把归因引到错的那一层。 */
inline std::thread ServeFakeRelay(transport::Listener* listener, FakeRelayPlan plan) {
  return std::thread([listener, plan] {
    std::unique_ptr<transport::Socket> conn;
    const auto give_up =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(plan.accept_timeout_ms);
    for (;;) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                            give_up - std::chrono::steady_clock::now())
                            .count();
      // 0 不是「不试」而是「非阻塞试一次」（net.hpp 的 Accept 与 Recv 共用空轮询语义）。
      // 到点就返回会让 accept_timeout_ms = 0 的调用方一次 Accept 都没发生 —— 那与
      // 「对端没来」在外部看起来完全一样，而夹具正是被拿来证明"对端来没来"的。
      transport::Socket* raw = nullptr;
      const Status accepted =
          listener->Accept(&raw, left > 0 ? static_cast<std::uint32_t>(left) : 0u);
      if (IsOk(accepted) && raw != nullptr) {
        conn.reset(raw);
        break;
      }
      if (accepted != Status::Timeout || left <= 0) {
        return;
      }
    }
    // 收/发超时与 accept 预算**解耦**：accept_timeout_ms 只是「等对端多久」，把它顺带当发送
    // 超时用会让 0 预算的调用把发送也变成非阻塞（写不进去就被丢弃，而用例读到的只是「中继
    // 什么都没说」）。发一条几十字节的应答给它一个固定值。
    constexpr std::uint32_t kSendTimeoutMs = 1000;
    (void)conn->SetTimeout(250, kSendTimeoutMs);
    std::string prelude;
    if (plan.read_prelude) {
      (void)ReadPreludeLine(*conn, &prelude);
    }
    for (const FakeRelayStep& step : plan.steps) {
      if (!step.line.empty()) {
        const ByteSpan bytes =
            MakeSpan(reinterpret_cast<const std::uint8_t*>(step.line.data()), step.line.size());
        if (!IsOk(conn->Send(bytes))) {
          // 写不进去就关掉连接：让对端看到「链路断了」，而不是把「假中继沉默」这种
          // 说不清的信号留给断言去猜。
          conn->Close();
          return;
        }
      }
      if (step.hold_ms > 0) {
        HoldConnected(*conn, step.hold_ms);
      }
    }
    conn->Close();
  });
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_LOOPBACK_RELAY_HPP_
