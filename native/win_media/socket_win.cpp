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
//      Accept 也必须能在超时后返回 Timeout（否则薄壳无法响应 Ctrl+C）；SendSome 的
//      「只写这一拍能写的部分、写不下立刻返回」同样要求 socket 非阻塞（NYCD-511 L1：
//      阻塞 socket 会把 SendSome 变成整段阻塞写，tx_buf 恒空、慢链路背压判据失效）。
//      因此 TCP 套接字（含 accept 出来的连接）全程保持 FIONBIO=1，由 select 先等后调。

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdio>
#include <cstring>
#include <mutex>

#include "nycdesk/transport/net_bsd.hpp"
#include "nycdesk/transport/net_platform.hpp"
#include "nycdesk/transport/net_socket_ops.hpp"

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
  if (code == WSAEWOULDBLOCK) {
    return NetError::kWouldBlock;
  }
  if (code == WSAETIMEDOUT) {
    return NetError::kTimedOut;
  }
  return NetError::kFailure;
}

NetWaitResult WaitReady(NetHandle handle, bool writable, std::uint32_t timeout_ms) {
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
  if (ready > 0) {
    return NetWaitResult::kReady;
  }
  if (ready == 0) {
    return NetWaitResult::kTimeout;
  }
  return NetWaitResult::kError;  // SOCKET_ERROR：句柄失效等，不能当成超时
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
  return ListenAndQueryPort<SOCKET, int>(handle, target, address.length, port, out, real_port,
                                         [](SOCKET fd) { ::closesocket(fd); });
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
    const NetWaitResult waited = WaitReady(static_cast<NetHandle>(handle), true, timeout_ms);
    if (waited != NetWaitResult::kReady) {
      ::closesocket(handle);
      return waited == NetWaitResult::kError ? Status::IoError : Status::Timeout;
    }
    int error = 0;
    int length = static_cast<int>(sizeof(error));
    if (::getsockopt(handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 ||
        error != 0) {
      ::closesocket(handle);
      return Status::IoError;
    }
  }
  // 保持非阻塞：Send/Recv/SendSome 的等待都由 select 先做，见文件头第 4 点。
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
  u_long nonblocking = 1;
  if (::ioctlsocket(static_cast<SOCKET>(client), FIONBIO, &nonblocking) != 0) {
    return Status::IoError;
  }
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
//      回包永远不来"，比 TCP 抢绑更难查（TCP 至少会 RST）；
//   2. 数据报 socket 也必须非阻塞：等待由 NetBackend::wait（select）负责，超时 0 就是立即返回。
const NetUdpBackend kWinsockUdp{
    [](int family, int type, int protocol) -> NetHandle {
      const SOCKET handle = ::socket(family, type, protocol);
      if (handle == INVALID_SOCKET) {
        return kInvalidNetHandle;
      }
      SetOption(handle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
      u_long nonblocking = 1;
      ::ioctlsocket(handle, FIONBIO, &nonblocking);
      return static_cast<NetHandle>(handle);
    },
    [](NetHandle handle, const void* addr, unsigned int addr_len, std::uint16_t* out_port) -> Status {
      return BindAndQueryPort<SOCKET, int>(static_cast<SOCKET>(handle), addr, addr_len, out_port);
    },
    [](NetHandle handle, const char* data, std::size_t size, const void* addr,
       unsigned int addr_len) -> long {
      return SendToRaw<SOCKET, int>(static_cast<SOCKET>(handle), data, size, 0, addr, addr_len);
    },
    [](NetHandle handle, char* out, std::size_t size, unsigned char* from_addr,
       unsigned int* from_len) -> long {
      int length = static_cast<int>(sizeof(sockaddr_in));
      const int read = ::recvfrom(static_cast<SOCKET>(handle), out, static_cast<int>(size), 0,
                                  reinterpret_cast<sockaddr*>(from_addr), &length);
      if (read >= 0 && from_len != nullptr) {
        *from_len = static_cast<unsigned int>(length);
      }
      return read;
    },
};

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
