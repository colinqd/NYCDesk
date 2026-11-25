// Winsock2 版 socket 实现（transport/net.hpp 的平台侧）。
//
// 四个不写就会踩的点：
//   1. **WSAStartup 只能成功一次**：多线程同时 OpenListener 会重复调用，用 std::once_flag 收口；
//      重复 WSAStartup 虽不报错，但每次都要配对 WSACleanup，而 Cleanup 会关掉别人还在用的 socket。
//   2. **SO_EXCLUSIVEADDRUSE 而不是 SO_REUSEADDR**：Windows 上 REUSEADDR 的语义与 POSIX 相反 ——
//      它允许别的进程**抢绑**我们正在监听的端口，表现是"客户端随机连到别人的宿主"。
//   3. **TCP_NODELAY 必开**：交互类流量（键鼠事件）默认会被 Nagle 攒包 40ms，
//      体感就是"鼠标一顿一顿"。实时远控里这条不是优化项，是功能项。
//   4. **非阻塞 + select 超时**：Recv 的 "Timeout 是正常空轮询" 语义要求不能阻塞；
//      Accept 也必须能在超时后返回 Timeout（否则薄壳无法响应 Ctrl+C）。

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdio>
#include <cstring>
#include <mutex>

#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace transport {
namespace {

Status EnsureWinsock() {
  static std::once_flag once;
  static Status result = Status::Internal;
  std::call_once(once, [] {
    WSADATA data{};
    result = (WSAStartup(MAKEWORD(2, 2), &data) == 0) ? Status::Ok : Status::IoError;
  });
  return result;
}

// 把平台错误翻成 Status。区分"暂时不可用"与"链路坏了"是本层最有价值的翻译：
// 前者调用方该等，后者调用方该断开重连。
Status FromWsa(int code) {
  switch (code) {
    case WSAETIMEDOUT:
    case WSAEWOULDBLOCK:
      return Status::Timeout;
    case WSAECONNRESET:
    case WSAECONNABORTED:
    case WSAENOTCONN:
    case WSAECONNREFUSED:
      return Status::IoError;
    default:
      return Status::IoError;
  }
}

bool WaitReadable(SOCKET socket_handle, std::uint32_t timeout_ms) {
  fd_set read_set;
  FD_ZERO(&read_set);
  FD_SET(socket_handle, &read_set);
  timeval timeout{};
  timeout.tv_sec = static_cast<long>(timeout_ms / 1000u);
  timeout.tv_usec = static_cast<long>((timeout_ms % 1000u) * 1000u);
  const int ready = ::select(0, &read_set, nullptr, nullptr, &timeout);
  return ready > 0;
}

bool WaitWritable(SOCKET socket_handle, std::uint32_t timeout_ms) {
  fd_set write_set;
  FD_ZERO(&write_set);
  FD_SET(socket_handle, &write_set);
  timeval timeout{};
  timeout.tv_sec = static_cast<long>(timeout_ms / 1000u);
  timeout.tv_usec = static_cast<long>((timeout_ms % 1000u) * 1000u);
  const int ready = ::select(0, nullptr, &write_set, nullptr, &timeout);
  return ready > 0;
}

void SetOption(SOCKET handle, int level, int name, int value) {
  (void)::setsockopt(handle, level, name, reinterpret_cast<const char*>(&value), sizeof(value));
}

class WinSocket final : public Socket {
 public:
  explicit WinSocket(SOCKET handle) : handle_(handle) {}

  Status Send(ByteSpan data) override {
    if (handle_ == INVALID_SOCKET) {
      return Status::IoError;
    }
    std::size_t sent = 0;
    while (sent < data.size) {
      const int chunk = ::send(handle_, reinterpret_cast<const char*>(data.data) + sent,
                               static_cast<int>(data.size - sent), 0);
      if (chunk > 0) {
        sent += static_cast<std::size_t>(chunk);
        continue;
      }
      const int code = WSAGetLastError();
      if (code == WSAEWOULDBLOCK) {
        if (!WaitWritable(handle_, send_timeout_ms_)) {
          return Status::Timeout;  // 全量或错误：超时也算失败，绝不假装写完了
        }
        continue;
      }
      return FromWsa(code);
    }
    return Status::Ok;
  }

  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    if (got == nullptr || out == nullptr) {
      return Status::InvalidArgument;
    }
    *got = 0;
    if (handle_ == INVALID_SOCKET) {
      return Status::IoError;
    }
    if (cap == 0) {
      return Status::Ok;
    }
    // 0 的语义是「非阻塞轮询」（见 SetTimeout 契约），不是「无限等待」：
    // select 超时 0 会立刻返回，未就绪即 Timeout。若跳过这一步直接 recv，
    // 阻塞模式下的 socket 会永久卡住调用方（host/client 首拍就死锁）。
    if (!WaitReadable(handle_, recv_timeout_ms_)) {
      return Status::Timeout;
    }
    const int chunk = ::recv(handle_, static_cast<char*>(out), static_cast<int>(cap), 0);
    if (chunk > 0) {
      *got = static_cast<std::size_t>(chunk);
      return Status::Ok;
    }
    if (chunk == 0) {
      // 对端优雅关闭：这是"链路没了"，不是"暂时没数据"。
      return Status::IoError;
    }
    const int code = WSAGetLastError();
    return code == WSAEWOULDBLOCK ? Status::Timeout : FromWsa(code);
  }

  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    recv_timeout_ms_ = recv_ms;
    send_timeout_ms_ = send_ms == 0 ? 30000u : send_ms;
    return Status::Ok;
  }

  Status SetNoDelay(bool enabled) override {
    if (handle_ == INVALID_SOCKET) {
      return Status::IoError;
    }
    SetOption(handle_, IPPROTO_TCP, TCP_NODELAY, enabled ? 1 : 0);
    return Status::Ok;
  }

  Status SetKeepAlive(bool enabled) override {
    if (handle_ == INVALID_SOCKET) {
      return Status::IoError;
    }
    // 只开关 SO_KEEPALIVE，具体探测间隔用系统默认值：应用层心跳由 channel 负责，
    // 这里只是防止"对端静默消失"时连接永远不释放的兜底。
    SetOption(handle_, SOL_SOCKET, SO_KEEPALIVE, enabled ? 1 : 0);
    return Status::Ok;
  }

  void Close() override {
    if (handle_ != INVALID_SOCKET) {
      ::closesocket(handle_);
      handle_ = INVALID_SOCKET;
    }
  }

  ~WinSocket() override { Close(); }

 private:
  SOCKET handle_;
  std::uint32_t recv_timeout_ms_{0};
  std::uint32_t send_timeout_ms_{30000};
};

class WinListener final : public Listener {
 public:
  WinListener(SOCKET handle, std::uint16_t port) : handle_(handle), port_(port) {}

  Status Accept(Socket** out, std::uint32_t timeout_ms) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    if (handle_ == INVALID_SOCKET) {
      return Status::IoError;
    }
    if (!WaitReadable(handle_, timeout_ms)) {
      return Status::Timeout;
    }
    const SOCKET client = ::accept(handle_, nullptr, nullptr);
    if (client == INVALID_SOCKET) {
      return FromWsa(WSAGetLastError());
    }
    SetOption(client, IPPROTO_TCP, TCP_NODELAY, 1);
    *out = new WinSocket(client);
    return Status::Ok;
  }

  std::uint16_t bound_port() const override { return port_; }

  void Close() override {
    if (handle_ != INVALID_SOCKET) {
      ::closesocket(handle_);
      handle_ = INVALID_SOCKET;
    }
  }

  ~WinListener() override { Close(); }

 private:
  SOCKET handle_;
  std::uint16_t port_;
};

}  // namespace

Status OpenListener(const char* bind_addr, std::uint16_t port, Listener** out) {
  if (out == nullptr || bind_addr == nullptr) {
    return Status::InvalidArgument;
  }
  const Status started = EnsureWinsock();
  if (!IsOk(started)) {
    return started;
  }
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
  SOCKET handle = ::socket(found->ai_family, found->ai_socktype, found->ai_protocol);
  if (handle == INVALID_SOCKET) {
    ::freeaddrinfo(found);
    return Status::IoError;
  }
  // 见文件头第 2 点：Windows 上必须用 EXCLUSIVEADDRUSE，否则端口可被别的进程抢绑。
  SetOption(handle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
  if (::bind(handle, found->ai_addr, static_cast<int>(found->ai_addrlen)) != 0) {
    ::freeaddrinfo(found);
    ::closesocket(handle);
    return Status::IoError;
  }
  ::freeaddrinfo(found);
  if (::listen(handle, SOMAXCONN) != 0) {
    ::closesocket(handle);
    return Status::IoError;
  }
  sockaddr_in local{};
  int length = static_cast<int>(sizeof(local));
  std::uint16_t real_port = port;
  if (::getsockname(handle, reinterpret_cast<sockaddr*>(&local), &length) == 0) {
    real_port = ::ntohs(local.sin_port);  // 端口 0 绑定：这里拿内核分配的真实端口
  }
  *out = new WinListener(handle, real_port);
  return Status::Ok;
}

Status Dial(const Endpoint& endpoint, std::uint32_t timeout_ms, Socket** out) {
  if (out == nullptr || endpoint.host[0] == '\0') {
    return Status::InvalidArgument;
  }
  const Status started = EnsureWinsock();
  if (!IsOk(started)) {
    return started;
  }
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
  SOCKET handle = ::socket(found->ai_family, found->ai_socktype, found->ai_protocol);
  if (handle == INVALID_SOCKET) {
    ::freeaddrinfo(found);
    return Status::IoError;
  }
  u_long nonblocking = 1;
  ::ioctlsocket(handle, FIONBIO, &nonblocking);
  const int rc = ::connect(handle, found->ai_addr, static_cast<int>(found->ai_addrlen));
  ::freeaddrinfo(found);
  if (rc != 0) {
    const int code = WSAGetLastError();
    if (code != WSAEWOULDBLOCK) {
      ::closesocket(handle);
      return FromWsa(code);
    }
    if (!WaitWritable(handle, timeout_ms)) {
      ::closesocket(handle);
      return Status::Timeout;
    }
    int error = 0;
    int length = static_cast<int>(sizeof(error));
    if (::getsockopt(handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 || error != 0) {
      ::closesocket(handle);
      return Status::IoError;
    }
  }
  u_long blocking = 0;
  ::ioctlsocket(handle, FIONBIO, &blocking);
  SetOption(handle, IPPROTO_TCP, TCP_NODELAY, 1);
  *out = new WinSocket(handle);
  return Status::Ok;
}

}  // namespace transport
}  // namespace nycdesk
