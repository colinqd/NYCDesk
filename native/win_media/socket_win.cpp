// Winsock2 平台原语（transport/net.hpp 的平台侧，表定义见 transport/net_platform.hpp）。
//
// 契约逻辑（全量发送 / 空轮询超时 / 幂等关闭 / accept 重试）在
// common/src/transport/net_socket.cpp；本文件只填表，每个函数体都是 OS 调用。
//
// 四个不写就会踩的点：
//   1. **WSAStartup 只能成功一次**：多线程同时 OpenListener 会重复调用，用 std::once_flag 收口；
//      重复 WSAStartup 虽不报错，但每次都要配对 WSACleanup，而 Cleanup 会关掉别人还在用的 socket。
//   2. **SO_EXCLUSIVEADDRUSE 而不是 SO_REUSEADDR**：Windows 上 REUSEADDR 的语义与 POSIX 相反 ——
//      它允许别的进程**抢绑**我们正在监听的端口，表现是"客户端随机连到别人的宿主"。
//   3. **TCP_NODELAY 必开**：交互类流量（键鼠事件）默认会被 Nagle 攒包 40ms，
//      体感就是"鼠标一顿一顿"。实时远控里这条不是优化项，是功能项。
//   4. **非阻塞 + select 超时**：Recv 的 "Timeout 是正常空轮询" 语义要求不能阻塞；
//      Accept 也必须能在超时后返回 Timeout（否则薄壳无法响应 Ctrl+C）。除建连那一段
//      （必须非阻塞才能带超时）之外，Winsock 套接字保持阻塞模式，由 select 先等后调。

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdio>
#include <cstring>
#include <mutex>

#include "nycdesk/transport/net_bsd.hpp"
#include "nycdesk/transport/net_platform.hpp"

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

// 把平台错误翻成语义分类。区分"暂时不可用"与"链路坏了"是本层最有价值的翻译：
// 前者调用方该等，后者调用方该断开重连。
NetError ClassifyWsa(int code) {
  switch (code) {
    case WSAEWOULDBLOCK:
      return NetError::kWouldBlock;
    case WSAETIMEDOUT:
      return NetError::kTimedOut;
    case WSAECONNRESET:
    case WSAECONNABORTED:
    case WSAENOTCONN:
    case WSAECONNREFUSED:
      return NetError::kFailure;
    default:
      return NetError::kFailure;
  }
}

bool WaitReady(NetHandle handle, bool writable, std::uint32_t timeout_ms) {
  const SOCKET socket_handle = static_cast<SOCKET>(handle);
  fd_set read_set;
  fd_set write_set;
  FD_ZERO(&read_set);
  FD_ZERO(&write_set);
  FD_SET(socket_handle, writable ? &write_set : &read_set);
  timeval timeout{};
  timeout.tv_sec = static_cast<long>(timeout_ms / 1000u);
  timeout.tv_usec = static_cast<long>((timeout_ms % 1000u) * 1000u);
  const int ready = writable ? ::select(0, nullptr, &write_set, nullptr, &timeout)
                             : ::select(0, &read_set, nullptr, nullptr, &timeout);
  return ready > 0;
}

void SetOption(SOCKET handle, int level, int name, int value) {
  (void)::setsockopt(handle, level, name, reinterpret_cast<const char*>(&value), sizeof(value));
}

Status ListenTcp(const char* bind_addr, std::uint16_t port, NetHandle* out,
                 std::uint16_t* real_port) {
  ResolvedTcp address;
  const Status resolved = ResolveTcpAddress(bind_addr, port, true, &address);
  if (!IsOk(resolved)) {
    return resolved;
  }
  const sockaddr* target = reinterpret_cast<const sockaddr*>(address.bytes);
  const SOCKET handle = ::socket(address.family, address.type, address.protocol);
  if (handle == INVALID_SOCKET) {
    return Status::IoError;
  }
  // 见文件头第 2 点：Windows 上必须用 EXCLUSIVEADDRUSE，否则端口可被别的进程抢绑。
  SetOption(handle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
  if (::bind(handle, target, static_cast<int>(address.length)) != 0) {
    ::closesocket(handle);
    return Status::IoError;
  }
  if (::listen(handle, SOMAXCONN) != 0) {
    ::closesocket(handle);
    return Status::IoError;
  }
  sockaddr_in local{};
  int length = static_cast<int>(sizeof(local));
  *real_port = port;
  if (::getsockname(handle, reinterpret_cast<sockaddr*>(&local), &length) == 0) {
    *real_port = ::ntohs(local.sin_port);  // 端口 0 绑定：这里拿内核分配的真实端口
  }
  *out = static_cast<NetHandle>(handle);
  return Status::Ok;
}

Status ConnectTcp(const char* host, std::uint16_t port, std::uint32_t timeout_ms, NetHandle* out) {
  ResolvedTcp address;
  const Status resolved = ResolveTcpAddress(host, port, false, &address);
  if (!IsOk(resolved)) {
    return resolved;
  }
  const sockaddr* target = reinterpret_cast<const sockaddr*>(address.bytes);
  const SOCKET handle = ::socket(address.family, address.type, address.protocol);
  if (handle == INVALID_SOCKET) {
    return Status::IoError;
  }
  u_long nonblocking = 1;
  ::ioctlsocket(handle, FIONBIO, &nonblocking);
  const int rc = ::connect(handle, target, static_cast<int>(address.length));
  if (rc != 0) {
    const int code = WSAGetLastError();
    if (code != WSAEWOULDBLOCK) {
      ::closesocket(handle);
      return ClassifyWsa(code) == NetError::kTimedOut ? Status::Timeout : Status::IoError;
    }
    if (!WaitReady(static_cast<NetHandle>(handle), true, timeout_ms)) {
      ::closesocket(handle);
      return Status::Timeout;
    }
    int error = 0;
    int length = static_cast<int>(sizeof(error));
    if (::getsockopt(handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 ||
        error != 0) {
      ::closesocket(handle);
      return Status::IoError;
    }
  }
  // 建连结束回到阻塞模式：Send/Recv 都由 select 先等到就绪，见文件头第 4 点。
  u_long blocking = 0;
  ::ioctlsocket(handle, FIONBIO, &blocking);
  *out = static_cast<NetHandle>(handle);
  return Status::Ok;
}

NetHandle AcceptRaw(NetHandle listener) {
  const SOCKET client = ::accept(static_cast<SOCKET>(listener), nullptr, nullptr);
  // 失败时 Winsock 返回 INVALID_SOCKET（~0），落进 NetHandle 正好是 kInvalidNetHandle。
  return static_cast<NetHandle>(client);
}

Status PrepareAccepted(NetHandle client) {
  SetOption(static_cast<SOCKET>(client), IPPROTO_TCP, TCP_NODELAY, 1);
  return Status::Ok;
}

long SendRaw(NetHandle handle, const char* data, std::size_t size) {
  return ::send(static_cast<SOCKET>(handle), data, static_cast<int>(size), 0);
}

long RecvRaw(NetHandle handle, char* out, std::size_t size) {
  return ::recv(static_cast<SOCKET>(handle), out, static_cast<int>(size), 0);
}

NetError LastWsaError() { return ClassifyWsa(WSAGetLastError()); }

void CloseHandle(NetHandle handle) { ::closesocket(static_cast<SOCKET>(handle)); }

void SetNoDelay(NetHandle handle, bool enabled) {
  SetOption(static_cast<SOCKET>(handle), IPPROTO_TCP, TCP_NODELAY, enabled ? 1 : 0);
}

void SetKeepAlive(NetHandle handle, bool enabled) {
  SetOption(static_cast<SOCKET>(handle), SOL_SOCKET, SO_KEEPALIVE, enabled ? 1 : 0);
}

// ---- UDP（schema_rev 23 的 UDP 打洞） ----
//
// 与 TCP 的两处差别值得写下来：
//   1. **SO_EXCLUSIVEADDRUSE 同样要开**：UDP 端口被别的进程抢绑时，症状是"探测包发出去、
//      回包永远不来"，比 TCP 抢绑更难查（TCP 至少会 RST）。
//   2. recvfrom 之前先 select：空轮询语义（timeout 0 立即返回）要求不能阻塞在 recvfrom 上。

Status BindUdp(const char* bind_addr, std::uint16_t port, NetHandle* out, std::uint16_t* real_port) {
  ResolvedTcp address;
  const Status resolved = ResolveUdpAddress(bind_addr, port, true, &address);
  if (!IsOk(resolved)) {
    return resolved;
  }
  const sockaddr* target = reinterpret_cast<const sockaddr*>(address.bytes);
  const SOCKET handle = ::socket(address.family, address.type, address.protocol);
  if (handle == INVALID_SOCKET) {
    return Status::IoError;
  }
  SetOption(handle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
  if (::bind(handle, target, static_cast<int>(address.length)) != 0) {
    ::closesocket(handle);
    return Status::IoError;
  }
  sockaddr_in local{};
  int length = static_cast<int>(sizeof(local));
  *real_port = port;
  if (::getsockname(handle, reinterpret_cast<sockaddr*>(&local), &length) == 0) {
    *real_port = ::ntohs(local.sin_port);
  }
  // UDP socket 必须非阻塞：RecvFrom 的超时由 select 负责，0 就是立即返回。
  u_long nonblocking = 1;
  ::ioctlsocket(handle, FIONBIO, &nonblocking);
  *out = static_cast<NetHandle>(handle);
  return Status::Ok;
}

long SendToUdp(NetHandle handle, const char* data, std::size_t size, const void* addr,
               unsigned int addr_len) {
  return ::sendto(static_cast<SOCKET>(handle), data, static_cast<int>(size), 0,
                  static_cast<const sockaddr*>(addr), static_cast<int>(addr_len));
}

long RecvFromUdp(NetHandle handle, char* out, std::size_t size, char* from_host, std::size_t host_cap,
                 std::uint16_t* from_port, std::uint32_t timeout_ms) {
  const SOCKET socket_handle = static_cast<SOCKET>(handle);
  fd_set read_set;
  FD_ZERO(&read_set);
  FD_SET(socket_handle, &read_set);
  timeval timeout{};
  timeout.tv_sec = static_cast<long>(timeout_ms / 1000u);
  timeout.tv_usec = static_cast<long>((timeout_ms % 1000u) * 1000u);
  const int ready = ::select(0, &read_set, nullptr, nullptr, &timeout);
  if (ready == 0) {
    return 0;  // 超时：正常空轮询
  }
  if (ready < 0) {
    return -1;
  }
  sockaddr_in from{};
  int from_length = static_cast<int>(sizeof(from));
  const int read = ::recvfrom(socket_handle, out, static_cast<int>(size), 0,
                              reinterpret_cast<sockaddr*>(&from), &from_length);
  if (read < 0) {
    return -1;
  }
  if (from_host != nullptr && host_cap > 0) {
    // 数值地址即可（打洞用的永远是字面量），不做反解 —— 反解会引入 DNS，且在超时路径上。
    *from_host = '\0';
    ::inet_ntop(AF_INET, &from.sin_addr, from_host, static_cast<socklen_t>(host_cap));
  }
  if (from_port != nullptr) {
    *from_port = ::ntohs(from.sin_port);
  }
  return read;
}

const NetUdpBackend kWinsockUdp{&BindUdp, &SendToUdp, &RecvFromUdp};

const NetBackend kWinsockNet{
    &EnsureWinsock, &ListenTcp,     &ConnectTcp,     &AcceptRaw,  &PrepareAccepted,
    &WaitReady,     &SendRaw,       &RecvRaw,        &LastWsaError, &CloseHandle,
    &SetNoDelay,    &SetKeepAlive,
};

}  // namespace

const NetBackend& PlatformNet() { return kWinsockNet; }

const NetUdpBackend& PlatformUdp() { return kWinsockUdp; }

}  // namespace transport
}  // namespace nycdesk
