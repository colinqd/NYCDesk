// POSIX 平台原语（transport/net.hpp 的平台侧，表定义见 transport/net_platform.hpp）。
//
// 契约逻辑（全量发送 / 空轮询超时 / 幂等关闭 / accept 重试）在
// common/src/transport/net_socket.cpp；本文件只填表，每个函数体都是 OS 调用。
//
// Linux 侧有四个必须单独说清的点：
//   1. **SO_REUSEADDR**：POSIX 语义与 Winsock 相反。这里只是让服务端重启时能跨过
//      TIME_WAIT 重新绑定，并不会像 Winsock 的 REUSEADDR 那样允许别的进程抢绑正在监听的端口。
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

#include "nycdesk/transport/net_bsd.hpp"
#include "nycdesk/transport/net_platform.hpp"

namespace nycdesk {
namespace transport {
namespace {

// POSIX 没有 Winsock 那样的进程级初始化，这里只为让表的两列对齐。
Status InitPosix() { return Status::Ok; }

// MSG_NOSIGNAL 是 Linux 专有；没有它的平台退回 0（本文件只在 Linux 编译，这里只是防御）。
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

// 把 errno 翻成语义分类。区分「暂时不可用」与「链路坏了」是本层最有价值的翻译：
// 前者调用方该等，后者调用方该断开重连。
NetError ClassifyErrno(int code) {
  switch (code) {
    case EAGAIN:  // Linux 上 EAGAIN == EWOULDBLOCK
      return NetError::kWouldBlock;
    case EINTR:
      return NetError::kInterrupted;
    case ETIMEDOUT:
      return NetError::kTimedOut;
    case ECONNRESET:
    case ECONNABORTED:
    case ENOTCONN:
    case ECONNREFUSED:
    case EPIPE:
      return NetError::kFailure;
    default:
      return NetError::kFailure;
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
bool WaitReady(NetHandle handle, bool writable, std::uint32_t timeout_ms) {
  pollfd entry{};
  entry.fd = static_cast<int>(handle);
  entry.events = writable ? POLLOUT : POLLIN;
  int ready = 0;
  do {
    ready = ::poll(&entry, 1, static_cast<int>(timeout_ms));
  } while (ready < 0 && errno == EINTR);
  return ready > 0;
}

void SetOption(int fd, int level, int name, int value) {
  (void)::setsockopt(fd, level, name, &value, sizeof(value));
}

Status ListenTcp(const char* bind_addr, std::uint16_t port, NetHandle* out,
                 std::uint16_t* real_port) {
  ResolvedTcp address;
  const Status resolved = ResolveTcpAddress(bind_addr, port, true, &address);
  if (!IsOk(resolved)) {
    return resolved;
  }
  const sockaddr* target = reinterpret_cast<const sockaddr*>(address.bytes);
  const int fd = ::socket(address.family, address.type, address.protocol);
  if (fd < 0) {
    return Status::IoError;
  }
  // 见文件头第 1 点：POSIX 的 REUSEADDR 只解决 TIME_WAIT 重绑，不开放端口抢占。
  SetOption(fd, SOL_SOCKET, SO_REUSEADDR, 1);
  if (!SetNonBlocking(fd)) {
    ::close(fd);
    return Status::IoError;
  }
  if (::bind(fd, target, address.length) != 0) {
    ::close(fd);
    return Status::IoError;
  }
  if (::listen(fd, SOMAXCONN) != 0) {
    ::close(fd);
    return Status::IoError;
  }
  sockaddr_in local{};
  socklen_t length = sizeof(local);
  *real_port = port;
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&local), &length) == 0) {
    *real_port = ::ntohs(local.sin_port);  // 端口 0 绑定：这里拿内核分配的真实端口
  }
  *out = static_cast<NetHandle>(fd);
  return Status::Ok;
}

Status ConnectTcp(const char* host, std::uint16_t port, std::uint32_t timeout_ms, NetHandle* out) {
  ResolvedTcp address;
  const Status resolved = ResolveTcpAddress(host, port, false, &address);
  if (!IsOk(resolved)) {
    return resolved;
  }
  const sockaddr* target = reinterpret_cast<const sockaddr*>(address.bytes);
  const int fd = ::socket(address.family, address.type, address.protocol);
  if (fd < 0) {
    return Status::IoError;
  }
  if (!SetNonBlocking(fd)) {
    ::close(fd);
    return Status::IoError;
  }
  const int rc = ::connect(fd, target, address.length);
  if (rc != 0) {
    const int code = errno;
    // EINTR 时内核仍在异步建连，按 EINPROGRESS 处理；真正的结果由 SO_ERROR 给出。
    if (code != EINPROGRESS && code != EINTR) {
      ::close(fd);
      return ClassifyErrno(code) == NetError::kTimedOut ? Status::Timeout : Status::IoError;
    }
    if (!WaitReady(static_cast<NetHandle>(fd), true, timeout_ms)) {
      ::close(fd);
      return Status::Timeout;
    }
    int error = 0;
    socklen_t length = sizeof(error);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) != 0 || error != 0) {
      ::close(fd);
      return error != 0 ? (ClassifyErrno(error) == NetError::kTimedOut ? Status::Timeout
                                                                      : Status::IoError)
                        : Status::IoError;
    }
  }
  // 与 Winsock 相反：这里**不**回到阻塞模式，Send/Recv/Accept 一律先 poll（见文件头第 3 点）。
  *out = static_cast<NetHandle>(fd);
  return Status::Ok;
}

NetHandle AcceptRaw(NetHandle listener) {
  return static_cast<NetHandle>(::accept(static_cast<int>(listener), nullptr, nullptr));
}

Status PrepareAccepted(NetHandle client) {
  const int fd = static_cast<int>(client);
  // accept 返回的 fd 不带 O_NONBLOCK，必须补上，否则后续 Recv/Send 的 poll 语义失效。
  if (!SetNonBlocking(fd)) {
    return Status::IoError;
  }
  SetOption(fd, IPPROTO_TCP, TCP_NODELAY, 1);
  return Status::Ok;
}

long SendRaw(NetHandle handle, const char* data, std::size_t size) {
  return static_cast<long>(::send(static_cast<int>(handle), data, size, kSendFlags));
}

long RecvRaw(NetHandle handle, char* out, std::size_t size) {
  return static_cast<long>(::recv(static_cast<int>(handle), out, size, 0));
}

NetError LastErrno() { return ClassifyErrno(errno); }

void CloseHandle(NetHandle handle) { ::close(static_cast<int>(handle)); }

void SetNoDelay(NetHandle handle, bool enabled) {
  SetOption(static_cast<int>(handle), IPPROTO_TCP, TCP_NODELAY, enabled ? 1 : 0);
}

void SetKeepAlive(NetHandle handle, bool enabled) {
  SetOption(static_cast<int>(handle), SOL_SOCKET, SO_KEEPALIVE, enabled ? 1 : 0);
}

// ---- UDP（schema_rev 23 的 UDP 打洞） ----
//
// 与 TCP 的差别：sendto 每条数据报都要重新给目标（所以地址解析在 common 侧缓存），
// recvfrom 之前先 poll —— timeout 0 必须是「立即返回」，否则打洞状态机会被一条空轮询卡住。

Status BindUdp(const char* bind_addr, std::uint16_t port, NetHandle* out, std::uint16_t* real_port) {
  ResolvedTcp address;
  const Status resolved = ResolveUdpAddress(bind_addr, port, true, &address);
  if (!IsOk(resolved)) {
    return resolved;
  }
  const sockaddr* target = reinterpret_cast<const sockaddr*>(address.bytes);
  const int fd = ::socket(address.family, address.type, address.protocol);
  if (fd < 0) {
    return Status::IoError;
  }
  SetOption(fd, SOL_SOCKET, SO_REUSEADDR, 1);
  if (::bind(fd, target, static_cast<socklen_t>(address.length)) != 0) {
    ::close(fd);
    return Status::IoError;
  }
  sockaddr_in local{};
  socklen_t length = static_cast<socklen_t>(sizeof(local));
  *real_port = port;
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&local), &length) == 0) {
    *real_port = ::ntohs(local.sin_port);
  }
  if (!SetNonBlocking(fd)) {
    ::close(fd);
    return Status::IoError;
  }
  *out = static_cast<NetHandle>(fd);
  return Status::Ok;
}

long SendToUdp(NetHandle handle, const char* data, std::size_t size, const void* addr,
               unsigned int addr_len) {
  return static_cast<long>(::sendto(static_cast<int>(handle), data, size, kSendFlags,
                                    static_cast<const sockaddr*>(addr),
                                    static_cast<socklen_t>(addr_len)));
}

long RecvFromUdp(NetHandle handle, char* out, std::size_t size, char* from_host, std::size_t host_cap,
                 std::uint16_t* from_port, std::uint32_t timeout_ms) {
  const int fd = static_cast<int>(handle);
  pollfd entry{};
  entry.fd = fd;
  entry.events = POLLIN;
  const int ready = ::poll(&entry, 1, static_cast<int>(timeout_ms));
  if (ready == 0) {
    return 0;  // 超时：正常空轮询
  }
  if (ready < 0) {
    return errno == EINTR ? 0 : -1;
  }
  sockaddr_in from{};
  socklen_t from_length = static_cast<socklen_t>(sizeof(from));
  const ssize_t read = ::recvfrom(fd, out, size, 0, reinterpret_cast<sockaddr*>(&from), &from_length);
  if (read < 0) {
    return (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
  }
  if (from_host != nullptr && host_cap > 0) {
    *from_host = '\0';
    ::inet_ntop(AF_INET, &from.sin_addr, from_host, static_cast<socklen_t>(host_cap));
  }
  if (from_port != nullptr) {
    *from_port = ::ntohs(from.sin_port);
  }
  return static_cast<long>(read);
}

const NetUdpBackend kPosixUdp{&BindUdp, &SendToUdp, &RecvFromUdp};

const NetBackend kPosixNet{
    &InitPosix,   &ListenTcp,  &ConnectTcp,   &AcceptRaw,    &PrepareAccepted,
    &WaitReady,   &SendRaw,    &RecvRaw,      &LastErrno,    &CloseHandle,
    &SetNoDelay,  &SetKeepAlive,
};

}  // namespace

const NetBackend& PlatformNet() { return kPosixNet; }

const NetUdpBackend& PlatformUdp() { return kPosixUdp; }

}  // namespace transport
}  // namespace nycdesk
