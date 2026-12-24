// net.hpp 契约的唯一实现：在平台句柄之上只做契约逻辑，OS 调用全部经 PlatformNet() 转出。
//
// 这里放的每一条都是「不随 OS 变」的规则，逐条对应 net.hpp 头部的一种真实故障：
//   * Send 全量或错误：半写会让后续每一帧错位，而错位后的报错点离原因很远；
//   * SendSome 只写这一拍能写的部分：慢链路上"等写完"会把整拍 Tick 堵住（NYCD-132）；
//   * Recv 的超时是空轮询而不是「无限等待」：跳过等待直接 recv 会让阻塞套接字
//     永久卡住调用方（host/client 首拍就死锁）；
//   * chunk == 0 是对端关闭（链路没了），不是「暂时没数据」；
//   * Close 幂等，关闭后任何方法返回 IoError 而不是崩溃。
// 平台差异（errno/WSA、poll/select、close/closesocket）只在 net_platform.hpp 的表里出现。

#include "nycdesk/transport/net.hpp"

#include <cstddef>
#include <cstdint>

#include "nycdesk/transport/net_platform.hpp"

namespace nycdesk {
namespace transport {
namespace {

constexpr std::uint32_t kDefaultSendTimeoutMs = 30000;
// 一次 SendSome 最多做几轮 send()。有界是为了让"每次只吞 1 字节"的病态对端不能把
// 一拍 Tick 拖成几万次系统调用；正常情况下第一轮就把 data 全部交出去了。
constexpr int kSendSomeRounds = 16;

// 把平台错误分类翻成收发的三种结局：继续、超时、链路错误。
// 单独写成一处的理由是 Send 与 Recv 对 kWouldBlock 的反应不同（Send 等一下继续写，
// Recv 直接返回 Timeout），其余分支必须完全一致，否则两条路径会给出不同语义。
Status IoSendFailure(NetError error) {
  return error == NetError::kTimedOut ? Status::Timeout : Status::IoError;
}

class HandleSocket final : public Socket {
 public:
  HandleSocket(const NetBackend& net, NetHandle handle) noexcept : net_(net), handle_(handle) {}

  HandleSocket(const HandleSocket&) = delete;
  HandleSocket& operator=(const HandleSocket&) = delete;

  Status Send(ByteSpan data) override {
    if (handle_ == kInvalidNetHandle) {
      return Status::IoError;
    }
    std::size_t sent = 0;
    while (sent < data.size) {
      const long chunk = net_.send(handle_, reinterpret_cast<const char*>(data.data) + sent,
                                   data.size - sent);
      if (chunk > 0) {
        sent += static_cast<std::size_t>(chunk);
        continue;
      }
      if (chunk == 0) {
        return Status::IoError;  // len > 0 时 send 返回 0 只可能是异常实现
      }
      const NetError error = net_.last_error();
      if (error == NetError::kInterrupted) {
        continue;
      }
      if (error == NetError::kWouldBlock) {
        const NetWaitResult waited = net_.wait(handle_, true, send_timeout_ms_);
        const Status wait_status = WaitToStatus(waited, Status::Timeout);
        if (wait_status != Status::Ok) {
          return wait_status;  // 超时也算失败，绝不假装写完了；等待出错报 IoError
        }
        continue;
      }
      return IoSendFailure(error);
    }
    return Status::Ok;
  }

  // 非阻塞写：能塞多少塞多少，塞不下就**立刻返回**（*sent 是已经交出去的字节数）。
  // 与 Send 的唯一区别就是"不在这里等" —— 等的代价是整拍 Tick（见 net.hpp 第 2 条）。
  Status SendSome(ByteSpan data, std::size_t* sent) override {
    if (sent == nullptr) {
      return Status::InvalidArgument;
    }
    *sent = 0;
    if (handle_ == kInvalidNetHandle) {
      return Status::IoError;
    }
    if (data.size == 0) {
      return Status::Ok;
    }
    // 先问一次"现在能写吗"，超时 0：这就是"非阻塞"。不能写 = 内核缓冲满，
    // 对端只是还没读走，**不是**链路故障；但等待本身出错（句柄失效）必须报 IoError。
    const NetWaitResult writable = net_.wait(handle_, true, 0);
    const Status wait_status = WaitToStatus(writable, Status::Ok);
    if (wait_status != Status::Ok) {
      return wait_status;
    }
    for (int round = 0; round < kSendSomeRounds; ++round) {
      const long chunk = net_.send(handle_, reinterpret_cast<const char*>(data.data) + *sent,
                                   data.size - *sent);
      if (chunk > 0) {
        *sent += static_cast<std::size_t>(chunk);
        if (*sent >= data.size) {
          return Status::Ok;
        }
        continue;
      }
      if (chunk == 0) {
        return Status::IoError;  // len > 0 时 send 返回 0 只可能是异常实现
      }
      const NetError error = net_.last_error();
      if (error == NetError::kInterrupted) {
        continue;
      }
      if (error == NetError::kWouldBlock || error == NetError::kTimedOut) {
        return Status::Ok;   // 内核吞不下了：剩下的下一拍继续
      }
      return IoSendFailure(error);
    }
    return Status::Ok;   // 这一拍已经写够了，剩的下一拍再说
  }

  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    if (out == nullptr || got == nullptr) {
      return Status::InvalidArgument;
    }
    *got = 0;
    if (handle_ == kInvalidNetHandle) {
      return Status::IoError;
    }
    if (cap == 0) {
      return Status::Ok;
    }
    // 0 的语义是「非阻塞轮询」（见 SetTimeout 契约），不是「无限等待」。
    const NetWaitResult readable = net_.wait(handle_, false, recv_timeout_ms_);
    const Status wait_status = WaitToStatus(readable, Status::Timeout);
    if (wait_status != Status::Ok) {
      return wait_status;
    }
    for (;;) {
      const long chunk = net_.recv(handle_, static_cast<char*>(out), cap);
      if (chunk > 0) {
        *got = static_cast<std::size_t>(chunk);
        return Status::Ok;
      }
      if (chunk == 0) {
        // 对端优雅关闭：这是「链路没了」，不是「暂时没数据」。
        return Status::IoError;
      }
      const NetError error = net_.last_error();
      if (error == NetError::kInterrupted) {
        continue;
      }
      if (error == NetError::kWouldBlock || error == NetError::kTimedOut) {
        return Status::Timeout;
      }
      return Status::IoError;
    }
  }

  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    recv_timeout_ms_ = recv_ms;
    send_timeout_ms_ = send_ms == 0 ? kDefaultSendTimeoutMs : send_ms;
    return Status::Ok;
  }

  Status SetNoDelay(bool enabled) override {
    if (handle_ == kInvalidNetHandle) {
      return Status::IoError;
    }
    net_.set_nodelay(handle_, enabled);
    return Status::Ok;
  }

  Status SetKeepAlive(bool enabled) override {
    if (handle_ == kInvalidNetHandle) {
      return Status::IoError;
    }
    // 只开关 SO_KEEPALIVE，探测间隔用系统默认值：应用层心跳由 channel 负责，
    // 这里只是防止「对端静默消失」时连接永远不释放的兜底。
    net_.set_keepalive(handle_, enabled);
    return Status::Ok;
  }

  void Close() override {
    if (handle_ != kInvalidNetHandle) {
      net_.close(handle_);
      handle_ = kInvalidNetHandle;
    }
  }

  ~HandleSocket() override { Close(); }

 private:
  const NetBackend& net_;
  NetHandle handle_;
  std::uint32_t recv_timeout_ms_{0};
  std::uint32_t send_timeout_ms_{kDefaultSendTimeoutMs};
};

class HandleListener final : public Listener {
 public:
  HandleListener(const NetBackend& net, NetHandle handle, std::uint16_t port) noexcept
      : net_(net), handle_(handle), port_(port) {}

  HandleListener(const HandleListener&) = delete;
  HandleListener& operator=(const HandleListener&) = delete;

  Status Accept(Socket** out, std::uint32_t timeout_ms) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    *out = nullptr;
    if (handle_ == kInvalidNetHandle) {
      return Status::IoError;
    }
    const NetWaitResult ready = net_.wait(handle_, false, timeout_ms);
    const Status wait_status = WaitToStatus(ready, Status::Timeout);
    if (wait_status != Status::Ok) {
      return wait_status;
    }
    NetHandle client = kInvalidNetHandle;
    for (;;) {
      client = net_.accept(handle_);
      if (client != kInvalidNetHandle) {
        break;
      }
      const NetError error = net_.last_error();
      if (error == NetError::kInterrupted) {
        continue;
      }
      // 就绪之后还拿不到连接（kWouldBlock）说明别的 accept 抢先了：
      // 按空轮询语义返回 Timeout，与 net.hpp 契约一致。
      return error == NetError::kFailure || error == NetError::kNone ? Status::IoError
                                                                    : Status::Timeout;
    }
    const Status prepared = net_.prepare_accepted(client);
    if (!IsOk(prepared)) {
      net_.close(client);
      return Status::IoError;
    }
    *out = new HandleSocket(net_, client);
    return Status::Ok;
  }

  std::uint16_t bound_port() const override { return port_; }

  void Close() override {
    if (handle_ != kInvalidNetHandle) {
      net_.close(handle_);
      handle_ = kInvalidNetHandle;
    }
  }

  ~HandleListener() override { Close(); }

 private:
  const NetBackend& net_;
  NetHandle handle_;
  std::uint16_t port_;
};

}  // namespace

Status OpenListener(const char* bind_addr, std::uint16_t port, Listener** out) {
  if (out == nullptr || bind_addr == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  const NetBackend& net = PlatformNet();
  const Status started = net.init();
  if (!IsOk(started)) {
    return started;
  }
  NetHandle handle = kInvalidNetHandle;
  std::uint16_t real_port = port;
  const Status opened = net.listen_tcp(bind_addr, port, &handle, &real_port);
  if (!IsOk(opened)) {
    return opened;
  }
  *out = new HandleListener(net, handle, real_port);
  return Status::Ok;
}

Status Dial(const Endpoint& endpoint, std::uint32_t timeout_ms, Socket** out) {
  if (out == nullptr || endpoint.host[0] == '\0') {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  const NetBackend& net = PlatformNet();
  const Status started = net.init();
  if (!IsOk(started)) {
    return started;
  }
  NetHandle handle = kInvalidNetHandle;
  const Status connected = net.connect_tcp(endpoint.host, endpoint.port, timeout_ms, &handle);
  if (!IsOk(connected)) {
    return connected;
  }
  // 交互流量（键鼠/心跳）必须关 Nagle，默认攒包 40ms 的体感就是「鼠标一顿一顿」。
  net.set_nodelay(handle, true);
  *out = new HandleSocket(net, handle);
  return Status::Ok;
}

}  // namespace transport
}  // namespace nycdesk
