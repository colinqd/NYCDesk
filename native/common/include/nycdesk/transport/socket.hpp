// 传输层 socket 的**纯声明**（平台实现分别在 win_media/socket_win.cpp、linux_media/socket_linux.cpp）。
//
// 为什么接口在 common、实现在平台（D3）：`native/common` 的平台无关性自检是 grep 平台头，
// 一旦在这里写 `#ifdef _WIN32` + `<winsock2.h>`，那条自检就失效了，而且这是平台代码下沉的入口。
// 接口放 common 的好处是 framing / channel / 重连策略全部可单测（用 tests/native/fake_socket.hpp 的内存管道）。
//
// 语义约定（三条，都直接对应一种真实故障）：
//   1. `Send` 是**全量或错误**：不允许返回"写了半条"。半写会让后续每一帧都错位，
//      而错位后的报错点离原因很远。平台实现自己循环 send。
//   2. `Recv` 带超时且**不保证**一次给一整帧：它只搬运当前可读的字节（可能 1 字节）。
//      消息边界由 transport/framing.hpp 负责，socket 层不懂消息。
//   3. `Close` 幂等；`Close` 之后再调用任何方法都不得崩溃（返回 IoError）。

#ifndef NYCDESK_TRANSPORT_SOCKET_HPP_
#define NYCDESK_TRANSPORT_SOCKET_HPP_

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

class Socket {
 public:
  virtual ~Socket() = default;
  // 全量发送或返回错误。Ok 表示"整块都交给内核了"。
  virtual Status Send(ByteSpan data) = 0;
  // 收当前可读字节。got 可以为 0 且返回 Ok（对端还没发东西）。
  // timeout_ms 到点无数据返回 Status::Timeout（**不是**错误，是正常的空轮询）。
  virtual Status Recv(void* out, std::size_t cap, std::size_t* got) = 0;
  virtual Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) = 0;
  virtual void Close() = 0;
};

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
Status DialTcp(const Endpoint& endpoint, std::uint32_t timeout_ms, Socket** out);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_SOCKET_HPP_
