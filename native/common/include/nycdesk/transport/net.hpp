// 传输层网络契约的**唯一入口**：Endpoint / Deadline / Socket / Listener / Dial。
//
// 为什么接口在 common、实现在平台（D3）：`native/common` 的平台无关性自检是 grep 平台头，
// 一旦在这里写 `#ifdef _WIN32` + `<winsock2.h>`，那条自检就失效了，而且这是平台代码下沉的入口。
// 接口放 common 的好处是 framing / channel / 重连策略全部可单测（用 tests/native/fake_socket.hpp 的内存管道）。
//
// 语义约定（五条，都直接对应一种真实故障）：
//   1. `Send` 是**全量或错误**：不允许返回"写了半条"。半写会让后续每一帧都错位，
//      而错位后的报错点离原因很远。平台实现自己循环 send。
//   2. `SendSome` 是**写一部分并报告字节数**（NYCD-132）：慢链路上"这一拍写了多少"才是
//      事实，"等它写完"会把整拍 Tick 堵住（400 kbps 上实测一次写 4.9 KB 堵 1.25 秒）。
//      它和 `Send` 的职责分工：既要"整块按序"的调用方用 `Send`，热循环用 `SendSome`。
//   3. `Recv` 带超时且**不保证**一次给一整帧：它只搬运当前可读的字节（可能 1 字节）。
//      消息边界由 transport/framing.hpp 负责，socket 层不懂消息。
//   4. `Close` 幂等；`Close` 之后再调用任何方法都不得崩溃（返回 IoError）。
//   5. 所有"总超时"必须用 `Deadline`（绝对时刻），禁止在重试循环里每轮重置超时 ——
//      后者会让慢发送/分片无限续期，握手能挂死到进程退出。

#ifndef NYCDESK_TRANSPORT_NET_HPP_
#define NYCDESK_TRANSPORT_NET_HPP_

#include <chrono>
#include <cstddef>
#include <cstdint>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace transport {

// 端点：host 用定长数组而不是 std::string —— 它是按值传进平台调用的 POD，
// 避免在跨层调用里悄悄分配/析构（也避免平台层 include <string> 之外的东西）。
struct Endpoint {
  char host[64];
  std::uint16_t port;
};

// 单调时钟上的绝对截止时间。建连/握手/单次接收共享同一个 deadline，
// 这样"慢发送"只会消耗预算，不会把预算续上。
class Deadline {
 public:
  static Deadline AfterMillis(std::uint32_t timeout_ms) noexcept {
    return Deadline(std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms));
  }

  // 剩余毫秒；已过期返回 0。
  // 不足 1ms 的非过期剩余返回 1：否则"还剩 0.4ms"会被调用方当成 0 直接放弃，
  // 在高频轮询里表现为随机的假超时。
  std::uint32_t RemainingMs() const noexcept {
    const auto now = std::chrono::steady_clock::now();
    if (now >= at_) {
      return 0;
    }
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(at_ - now).count();
    return remaining <= 0 ? 1u : static_cast<std::uint32_t>(remaining);
  }

  bool expired() const noexcept { return RemainingMs() == 0; }

 private:
  explicit Deadline(std::chrono::steady_clock::time_point at) noexcept : at_(at) {}
  std::chrono::steady_clock::time_point at_;
};

class Socket {
 public:
  virtual ~Socket() = default;
  // 全量发送或返回错误。Ok 表示"整块都交给内核了"。
  virtual Status Send(ByteSpan data) = 0;
  // 写**这一拍能写的那一部分**并报告写了几字节。契约见文件头第 2 条，细则：
  //   * Ok 只表示"这次调用没出错"，不代表 data 写完了；*sent ∈ [0, data.size]；
  //   * *sent 的那些字节已经交给了本层（内核缓冲或本层自己的出站缓冲），**不许再发**，
  //     调用方从 data.data + *sent 继续；
  //   * *sent == 0 且 Ok = 内核这会儿一个字节都吞不下。这**不是**链路故障 ——
  //     对端只是还没读走。判链路死活看心跳（见 channel.cpp 的 Tick 注释）。
  virtual Status SendSome(ByteSpan data, std::size_t* sent) = 0;
  // 收当前可读字节。got 可以为 0 且返回 Ok（对端还没发东西）。
  // timeout_ms 到点无数据返回 Status::Timeout（**不是**错误，是正常的空轮询）。
  virtual Status Recv(void* out, std::size_t cap, std::size_t* got) = 0;
  virtual Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) = 0;
  // 交互流量（键鼠/心跳）必须关 Nagle，否则默认攒包 40ms，体感"鼠标一顿一顿"。
  // 默认实现返回 NotSupported：不实现这两个能力的内存 FakeSocket 不必假装支持；
  // 平台实现必须覆盖（当前实现返回 Ok 或 IoError）。
  virtual Status SetNoDelay(bool enabled);
  // 系统级 keepalive 只是兜底（默认 2 小时）；应用层心跳仍由 channel 负责。
  virtual Status SetKeepAlive(bool enabled);
  virtual void Close() = 0;
};

inline Status Socket::SetNoDelay(bool /*enabled*/) { return Status::NotSupported; }
inline Status Socket::SetKeepAlive(bool /*enabled*/) { return Status::NotSupported; }

class Listener {
 public:
  virtual ~Listener() = default;
  // 接受一个连接；out 在 Ok 时由调用方接管所有权（delete）。
  // timeout_ms 到点返回 Status::Timeout（空轮询语义，和 Recv 一致）。
  virtual Status Accept(Socket** out, std::uint32_t timeout_ms) = 0;
  // 端口 0 绑定时返回内核分配的真实端口（测试必需：否则测试要猜端口、和别的进程抢）。
  virtual std::uint16_t bound_port() const = 0;
  virtual void Close() = 0;
};

// 平台实现：绑定并监听。port = 0 时由内核分配，真实端口用 bound_port() 取。
Status OpenListener(const char* bind_addr, std::uint16_t port, Listener** out);
// 平台实现：带超时连接。timeout_ms 用尽返回 Status::Timeout，其余失败返回 IoError。
// 成功时 *out 由调用方 delete；失败时 *out 保持 nullptr。
Status Dial(const Endpoint& endpoint, std::uint32_t timeout_ms, Socket** out);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_NET_HPP_
