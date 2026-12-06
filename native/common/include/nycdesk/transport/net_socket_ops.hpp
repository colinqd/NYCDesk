// 平台 socket 后端里**逐行相同**的那几步的唯一定义处。
//
// 为什么单独一个头而不是塞进 net_platform.hpp：这里的函数体直接调用 `::bind` / `::getsockname`
// / `::sendto`，限定名在**模板定义点**就要可见，所以本头必须在平台文件包含完自己的 socket 头
// （`winsock2.h` / `sys/socket.h`）之后才 include。放错位置的表现是"某平台编译不过"，而不是运行期
// 出错 —— 但那种错误只在+cross 平台构建时才看得见，所以写在这里当规矩。
//
// 收进来的判据：**两端除句柄类型与长度类型之外逐字节相同**。目前是
//   * 绑定数据报/流端口并把内核分配的真实端口写回（bind → getsockname → ntohs）；
//   * 发一条数据报（sendto，唯一的差异是 flags：POSIX 要 MSG_NOSIGNAL）。
// 没有收进来的两步是平台语义确实相反的（见 net_platform.hpp 的头注释）：
// 监听端口的选项（SO_EXCLUSIVEADDRUSE vs SO_REUSEADDR + 非阻塞时机）与带超时建连
// （Windows 建连成功后回阻塞 + select，Linux 常驻非阻塞 + poll）—— 那两步合并需要
// 「建连后是否回阻塞」这类开关，是伪抽象的开始，所以它们留在各自平台文件里。

#ifndef NYCDESK_TRANSPORT_NET_SOCKET_OPS_HPP_
#define NYCDESK_TRANSPORT_NET_SOCKET_OPS_HPP_

#include <cstddef>
#include <cstdint>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net_platform.hpp"

namespace nycdesk {
namespace transport {

// 绑定一个已建好的端口并取回真实端口（port = 0 时由内核分配）。
// Handle：POSIX fd 或 Winsock SOCKET；Length：Linux 的 socklen_t 或 Winsock 的 int。
template <typename Handle, typename Length>
Status BindAndQueryPort(Handle handle, const void* addr, unsigned int addr_len,
                        std::uint16_t* out_port) {
  if (::bind(handle, static_cast<const sockaddr*>(addr), static_cast<Length>(addr_len)) != 0) {
    return Status::IoError;
  }
  sockaddr_in local{};
  Length length = static_cast<Length>(sizeof(local));
  if (out_port == nullptr ||
      ::getsockname(handle, reinterpret_cast<sockaddr*>(&local), &length) != 0) {
    return Status::IoError;
  }
  *out_port = ::ntohs(local.sin_port);  // 端口 0 绑定：这里拿内核分配的真实端口
  return Status::Ok;
}

// 监听端口的**共同尾巴**：bind → listen → getsockname（写回真实端口）→ 交出句柄。
//
// 只有尾巴共用，前面那一步各不相同而且**顺序有意义**：Windows 必须先
// SO_EXCLUSIVEADDRUSE（否则端口可被抢绑），POSIX 是 SO_REUSEADDR + 建连前置非阻塞。
// 所以调用方各自做完自己那一步再进来，这里不接管"怎么建 socket"（见本头文件开头）。
template <typename Handle, typename Length, typename CloseFn>
Status ListenAndQueryPort(Handle handle, const void* addr, unsigned int addr_len,
                          std::uint16_t requested_port, NetHandle* out, std::uint16_t* real_port,
                          CloseFn close_fn) {
  if (::bind(handle, static_cast<const sockaddr*>(addr), static_cast<Length>(addr_len)) != 0) {
    close_fn(handle);
    return Status::IoError;
  }
  if (::listen(handle, SOMAXCONN) != 0) {
    close_fn(handle);
    return Status::IoError;
  }
  sockaddr_in local{};
  Length length = static_cast<Length>(sizeof(local));
  *real_port = requested_port;
  if (::getsockname(handle, reinterpret_cast<sockaddr*>(&local), &length) == 0) {
    *real_port = ::ntohs(local.sin_port);  // 端口 0 绑定：这里拿内核分配的真实端口
  }
  *out = static_cast<NetHandle>(handle);
  return Status::Ok;
}

// 发一条数据报。flags 是唯一需要按平台传的东西（POSIX 用 MSG_NOSIGNAL 堵住 SIGPIPE，
// Windows 没有这个选项，传 0）。
template <typename Handle, typename Length>
long SendToRaw(Handle handle, const char* data, std::size_t size, int flags, const void* addr,
               unsigned int addr_len) {
  return static_cast<long>(::sendto(handle, data, static_cast<Length>(size), flags,
                                    static_cast<const sockaddr*>(addr),
                                    static_cast<Length>(addr_len)));
}

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_NET_SOCKET_OPS_HPP_
