// 真会话探针：拿空闲端口、拨号、把 socket 包成 Channel、按节拍推进并收消息。
//
// 为什么抽出来：这些是**每个跨进程/进程内会话用例**都要写一遍的同一段（拨号 → 等到 Open →
// 推进通道 → 收消息）。各写一份的代价是双份的：一处改语义另一处不知道，而且 dup 门禁会把
// 第二份算成新增重复（2026-12-02 实测：viewport_ack_truth 与 host_parent_gone 两份样板
// 合起来吃掉 ~500 token 的余量）。
//
// 分工：**协议**（握手、消息编解码）留在 common 由产品代码提供；这里只有"把进程/线程和
// socket 连起来、按真实时间推进"这类测试脚手架。所以真实 SRP 仍是 RunClientHandshake，
// 这里不重写。

#ifndef NYCDESK_TESTS_SESSION_PROBE_HPP_
#define NYCDESK_TESTS_SESSION_PROBE_HPP_

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace test {

/**
 * 问内核要一个当前空闲的端口。
 *
 * 为什么不用 port = 0 让 RunHost 自己分配：真实端口它只打在 stdout 里，而进程内读自己的
 * stdout 会把用例输出一起吞掉。先绑一个 0 号端口问号再关掉，两次绑定之间的窗口是微秒级。
 */
inline std::uint16_t ReserveFreePort(const char* bind_addr = "127.0.0.1") {
  transport::Listener* listener = nullptr;
  if (!IsOk(transport::OpenListener(bind_addr, 0, &listener)) || listener == nullptr) {
    return 0;
  }
  const std::uint16_t port = listener->bound_port();
  listener->Close();
  delete listener;
  return port;
}

/** 127.0.0.1:port 的端点。回环用例里每个文件都写过一遍的四行。
 *
 *  用 snprintf 而不是 strncpy：本头会被 MSVC 的 /W4 /WX 用例编进去，strncpy 在那里是 C4996
 *  （warning as error）。 */
inline transport::Endpoint LoopbackEndpoint(std::uint16_t port) {
  transport::Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
  endpoint.port = port;
  return endpoint;
}

/** 拨号一次：成功交出 socket，失败返回 nullptr（内部的 socket 在这里收掉，不泄漏）。 */
inline transport::Socket* DialOnce(const transport::Endpoint& endpoint, std::uint32_t timeout_ms) {
  transport::Socket* socket = nullptr;
  if (!IsOk(transport::Dial(endpoint, timeout_ms, &socket))) {
    if (socket != nullptr) {
      socket->Close();
      delete socket;
    }
    return nullptr;
  }
  return socket;
}

/** 拨号直到成功或预算耗尽（被叫方的监听线程可能比我们晚几毫秒起来）。 */
inline Status DialWithRetry(const transport::Endpoint& endpoint, std::uint32_t total_ms,
                            transport::Socket** out, std::uint32_t attempt_ms = 200) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(total_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (IsOk(transport::Dial(endpoint, attempt_ms, out)) && *out != nullptr) {
      return Status::Ok;
    }
    *out = nullptr;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return Status::Timeout;
}

/**
 * 把已接通的 socket 包成 Channel 并等到 Open。
 *
 * 服务端侧用 `MakeConnectedChannel` 的语义就是"已建链"（初始即 Open），所以这里的等待
 * 只是让调用方拿到一个能直接发消息的对象，不引入第二套就绪判定。
 */
inline std::unique_ptr<transport::Channel> MakeOpenChannel(std::unique_ptr<transport::Socket> socket,
                                                           Clock& clock,
                                                           std::uint32_t wait_ms = 5000) {
  if (socket == nullptr) {
    return nullptr;
  }
  std::unique_ptr<transport::Channel> channel = transport::MakeConnectedChannel(
      std::move(socket), transport::ChannelConfig{}, clock);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (channel->state() == transport::ChannelState::Open) {
      return channel;
    }
    (void)channel->Tick(clock.NowUs() / 1000u);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return channel->state() == transport::ChannelState::Open ? std::move(channel) : nullptr;
}

/** 拨 127.0.0.1:port 并等通道进入 Open（10000ms）。失败返回 nullptr。 */
inline std::unique_ptr<transport::Channel> DialLoopbackChannel(std::uint16_t port, Clock& clock) {
  transport::Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
  endpoint.port = port;
  transport::Socket* raw = nullptr;
  if (!IsOk(DialWithRetry(endpoint, 10000, &raw))) {
    return nullptr;
  }
  return MakeOpenChannel(std::unique_ptr<transport::Socket>(raw), clock);
}

/**
 * 按真实时间推进通道，直到 [stop] 成立或预算耗尽。
 *
 * 每收到一条消息就交给 [on_message]（可为空）。返回 [stop] 是否在预算内成立。
 *
 * 为什么要持续 Tick：通道自带心跳与"3 s × 3 没收到字节就判死"的判定，客户端不推进就没人
 * 回心跳，被测宿主会在 ~9 s 后自己判死 —— 那时用例看到的"结束了"原因是链路超时，
 * 不是它真正在等的那个事件（host_parent_gone 的第一版就被这个骗过一次）。
 */
inline bool PumpUntil(transport::Channel& channel, Clock& clock, std::uint32_t timeout_ms,
                      const std::function<bool()>& stop,
                      const std::function<void(std::string_view)>& on_message = {}) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    (void)channel.Tick(clock.NowUs() / 1000u);
    for (;;) {
      std::vector<std::uint8_t> message;
      if (!IsOk(channel.PollMessage(&message))) {
        break;
      }
      if (on_message) {
        on_message(std::string_view(reinterpret_cast<const char*>(message.data()), message.size()));
      }
    }
    if (stop != nullptr && stop()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return stop != nullptr && stop();
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_SESSION_PROBE_HPP_
