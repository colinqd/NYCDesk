// Linux 平台 socket 实现（nycdesk/transport/net.hpp 的平台侧）。
//
// 与 native/win_media/socket_win.cpp 同构：非阻塞 fd + poll 等待，错误映射成 Status，
// 不抛异常表达可预期失败。Linux 侧有四个必须单独说清的点：
//   1. **SO_REUSEADDR**：POSIX 语义与 Windows 相反。这里只是让服务端重启时能跨过
//      TIME_WAIT 重新绑定，并不会像 Windows 的 REUSEADDR 那样允许别的进程抢绑正在监听的端口。
//   2. **SIGPIPE**：向已关闭的连接 send 默认会让整个进程收到 SIGPIPE 直接退出。
//      所有发送统一带 MSG_NOSIGNAL，把「对端没了」降级成 EPIPE → Status::IoError。
//   3. **一律 O_NONBLOCK**：Send/Recv/Accept 都先 poll 再系统调用，所以超时 0 就是
//      「立即返回 Timeout」的空轮询语义（net.hpp 契约 2），不会把调用方卡死。
//   4. **端口 0**：bind 之后用 getsockname 读内核分配的真实端口，由 bound_port() 暴露。

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>

#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace transport {
namespace {

// MSG_NOSIGNAL 是 Linux 专有；没有它的平台退回 0（本文件只在 Linux 编译，这里只是防御）。
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

// 把 errno 翻成 Status。区分「暂时不可用」与「链路坏了」是本层最有价值的翻译：
// 前者调用方该等，后者调用方该断开重连。
Status FromErrno(int code) {
  switch (code) {
    case EAGAIN:  // Linux 上 EAGAIN == EWOULDBLOCK
    case EINTR:
    case ETIMEDOUT:
      return Status::Timeout;
    case ECONNRESET:
    case ECONNABORTED:
    case ENOTCONN:
    case ECONNREFUSED:
    case EPIPE:
      return Status::IoError;
    default:
      return Status::IoError;
  }
}

bool SetNonBlocking(int fd) {
  const int flags = ::fcntl(fd, F_GETFL, 0);
  if (flags < 0) {
    return false;
  }
  return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

// 等待 fd 就绪。timeout_ms = 0 时立即返回（空轮询语义）；被信号打断就重试。
bool WaitReady(int fd, short events, std::uint32_t timeout_ms) {
  pollfd entry{};
  entry.fd = fd;
  entry.events = events;
  int ready = 0;
  do {
    ready = ::poll(&entry, 1, static_cast<int>(timeout_ms));
  } while (ready < 0 && errno == EINTR);
  return ready > 0;
}

void SetOption(int fd, int level, int name, int value) {
  (void)::setsockopt(fd, level, name, &value, sizeof(value));
}

class LinuxSocket final : public Socket {
 public:
  explicit LinuxSocket(int fd) : fd_(fd) {}

  Status Send(ByteSpan data) override {
    if (fd_ < 0) {
      return Status::IoError;
    }
    std::size_t sent = 0;
    while (sent < data.size) {
      const ssize_t chunk = ::send(fd_, data.data + sent, data.size - sent, kSendFlags);
      if (chunk > 0) {
        sent += static_cast<std::size_t>(chunk);
        continue;
      }
      if (chunk == 0) {
        return Status::IoError;  // len > 0 时 send 返回 0 只可能是异常实现
      }
      const int code = errno;
      if (code == EINTR) {
        continue;
      }
      if (code == EAGAIN) {
        if (!WaitReady(fd_, POLLOUT, send_timeout_ms_)) {
          return Status::Timeout;  // 超时也算失败，绝不假装写完了
        }
        continue;
      }
      return FromErrno(code);
    }
    return Status::Ok;
  }

  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    if (out == nullptr || got == nullptr) {
      return Status::InvalidArgument;
    }
    *got = 0;
    if (fd_ < 0) {
      return Status::IoError;
    }
    if (cap == 0) {
      return Status::Ok;
    }
    // 0 的语义是「非阻塞轮询」（见 SetTimeout 契约），不是「无限等待」。
    if (!WaitReady(fd_, POLLIN, recv_timeout_ms_)) {
      return Status::Timeout;
    }
    for (;;) {
      const ssize_t chunk = ::recv(fd_, out, cap, 0);
      if (chunk > 0) {
        *got = static_cast<std::size_t>(chunk);
        return Status::Ok;
      }
      if (chunk == 0) {
        // 对端优雅关闭：这是「链路没了」，不是「暂时没数据」。
        return Status::IoError;
      }
      const int code = errno;
      if (code == EINTR) {
        continue;
      }
      if (code == EAGAIN) {
        return Status::Timeout;
      }
      return FromErrno(code);
    }
  }

  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    recv_timeout_ms_ = recv_ms;
    send_timeout_ms_ = send_ms == 0 ? 30000u : send_ms;
    return Status::Ok;
  }

  Status SetNoDelay(bool enabled) override {
    if (fd_ < 0) {
      return Status::IoError;
    }
    SetOption(fd_, IPPROTO_TCP, TCP_NODELAY, enabled ? 1 : 0);
    return Status::Ok;
  }

  Status SetKeepAlive(bool enabled) override {
    if (fd_ < 0) {
      return Status::IoError;
    }
    // 只开关 SO_KEEPALIVE，探测间隔用系统默认值：应用层心跳由 channel 负责，
    // 这里只是防止「对端静默消失」时连接永远不释放的兜底。
    SetOption(fd_, SOL_SOCKET, SO_KEEPALIVE, enabled ? 1 : 0);
    return Status::Ok;
  }

  void Close() override {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

  ~LinuxSocket() override { Close(); }

 private:
  int fd_;
  std::uint32_t recv_timeout_ms_{0};
  std::uint32_t send_timeout_ms_{30000};
};

class LinuxListener final : public Listener {
 public:
  LinuxListener(int fd, std::uint16_t port) : fd_(fd), port_(port) {}

  Status Accept(Socket** out, std::uint32_t timeout_ms) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    *out = nullptr;
    if (fd_ < 0) {
      return Status::IoError;
    }
    if (!WaitReady(fd_, POLLIN, timeout_ms)) {
      return Status::Timeout;
    }
    int client = -1;
    for (;;) {
      client = ::accept(fd_, nullptr, nullptr);
      if (client >= 0) {
        break;
      }
      const int code = errno;
      if (code == EINTR) {
        continue;
      }
      return FromErrno(code);
    }
    // accept 返回的 fd 不带 O_NONBLOCK，必须补上，否则后续 Recv/Send 的 poll 语义失效。
    if (!SetNonBlocking(client)) {
      ::close(client);
      return Status::IoError;
    }
    SetOption(client, IPPROTO_TCP, TCP_NODELAY, 1);
    *out = new LinuxSocket(client);
    return Status::Ok;
  }

  std::uint16_t bound_port() const override { return port_; }

  void Close() override {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

  ~LinuxListener() override { Close(); }

 private:
  int fd_;
  std::uint16_t port_;
};

}  // namespace

Status OpenListener(const char* bind_addr, std::uint16_t port, Listener** out) {
  if (out == nullptr || bind_addr == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  hints.ai_flags = AI_PASSIVE;
  addrinfo* found = nullptr;
  char service[8] = {0};
  std::snprintf(service, sizeof(service), "%u", static_cast<unsigned>(port));
  if (::getaddrinfo(bind_addr, service, &hints, &found) != 0 || found == nullptr) {
    return Status::InvalidArgument;
  }
  const int fd = ::socket(found->ai_family, found->ai_socktype, found->ai_protocol);
  if (fd < 0) {
    ::freeaddrinfo(found);
    return Status::IoError;
  }
  // 见文件头第 1 点：POSIX 的 REUSEADDR 只解决 TIME_WAIT 重绑，不开放端口抢占。
  SetOption(fd, SOL_SOCKET, SO_REUSEADDR, 1);
  if (!SetNonBlocking(fd)) {
    ::freeaddrinfo(found);
    ::close(fd);
    return Status::IoError;
  }
  if (::bind(fd, found->ai_addr, found->ai_addrlen) != 0) {
    ::freeaddrinfo(found);
    ::close(fd);
    return Status::IoError;
  }
  ::freeaddrinfo(found);
  if (::listen(fd, SOMAXCONN) != 0) {
    ::close(fd);
    return Status::IoError;
  }
  sockaddr_in local{};
  socklen_t length = sizeof(local);
  std::uint16_t real_port = port;
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&local), &length) == 0) {
    real_port = ::ntohs(local.sin_port);  // 端口 0 绑定：这里拿内核分配的真实端口
  }
  *out = new LinuxListener(fd, real_port);
  return Status::Ok;
}

Status Dial(const Endpoint& endpoint, std::uint32_t timeout_ms, Socket** out) {
  if (out == nullptr || endpoint.host[0] == '\0') {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  addrinfo* found = nullptr;
  char service[8] = {0};
  std::snprintf(service, sizeof(service), "%u", static_cast<unsigned>(endpoint.port));
  if (::getaddrinfo(endpoint.host, service, &hints, &found) != 0 || found == nullptr) {
    return Status::InvalidArgument;
  }
  const int fd = ::socket(found->ai_family, found->ai_socktype, found->ai_protocol);
  if (fd < 0) {
    ::freeaddrinfo(found);
    return Status::IoError;
  }
  if (!SetNonBlocking(fd)) {
    ::freeaddrinfo(found);
    ::close(fd);
    return Status::IoError;
  }
  const int rc = ::connect(fd, found->ai_addr, found->ai_addrlen);
  ::freeaddrinfo(found);
  if (rc != 0) {
    const int code = errno;
    // EINTR 时内核仍在异步建连，按 EINPROGRESS 处理；真正的结果由 SO_ERROR 给出。
    if (code != EINPROGRESS && code != EINTR) {
      ::close(fd);
      return FromErrno(code);
    }
    if (!WaitReady(fd, POLLOUT, timeout_ms)) {
      ::close(fd);
      return Status::Timeout;
    }
    int error = 0;
    socklen_t length = sizeof(error);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) != 0 || error != 0) {
      ::close(fd);
      return error != 0 ? FromErrno(error) : Status::IoError;
    }
  }
  SetOption(fd, IPPROTO_TCP, TCP_NODELAY, 1);
  *out = new LinuxSocket(fd);
  return Status::Ok;
}

}  // namespace transport
}  // namespace nycdesk
