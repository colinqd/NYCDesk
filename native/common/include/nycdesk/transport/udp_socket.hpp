// UDP 数据报端点：打洞与可靠通道唯一认识的网络原语。
//
// 为什么不复用 net.hpp 的 Socket：Socket 的契约是**字节流**（Send 全量、Recv 可能给半帧）。
// UDP 的语义正好相反 —— 一次收发就是一条数据报，边界由内核保留，丢包与乱序是常态。
// 把两者塞进同一个接口，调用方就得靠注释记住"这一条可能是流也可能是包"，而错用一次
// （按流读）就是"打洞永远收不到回包"这种极难查的表现。
//
// 平台落点与 net.hpp 同一条纪律：接口与逻辑在 common，OS 调用只在 PlatformUdp() 那张表里，
// 所以打洞状态机（并发包、判超时、换目标）能用用户态 NAT 替身确定性单测。

#ifndef NYCDESK_TRANSPORT_UDP_SOCKET_HPP_
#define NYCDESK_TRANSPORT_UDP_SOCKET_HPP_

#include <cstddef>
#include <cstdint>
#include <string>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace transport {

// 一个 UDP 端点（host 定长数组，理由同 net.hpp 的 Endpoint：按值传进平台调用、不起堆）。
struct UdpAddress {
  char host[64]{};
  std::uint16_t port{0};

  bool valid() const noexcept { return port != 0 && host[0] != '\0'; }

  bool operator==(const UdpAddress& other) const {
    if (port != other.port) {
      return false;
    }
    for (std::size_t index = 0; index < sizeof(host); ++index) {
      const char a = host[index];
      const char b = other.host[index];
      if (a != b) {
        return false;
      }
      if (a == '\0') {
        return true;
      }
    }
    return true;
  }
  bool operator!=(const UdpAddress& other) const { return !(*this == other); }
};

// 文本化（日志与 reason 用）："a.b.c.d:port"。
std::string UdpAddressText(const UdpAddress& address);

class UdpSocket {
 public:
  virtual ~UdpSocket() = default;

  // 发一条数据报。UDP 要么整条发出、要么报错 —— 不存在"写了半条"。
  // Status::Busy = 内核发送缓冲满（应当稍后重试，不是链路故障）。
  virtual Status SendTo(const UdpAddress& to, ByteSpan payload) = 0;

  // 收一条数据报，最多等 timeout_ms（0 = 立即返回）。
  //   * Ok  且 *got > 0：收到一条，from（非空时）写入来源；
  //   * Timeout：这一等时间内没有数据报（**正常**，不是错误）；
  //   * IoError：socket 已关闭或平台报错。
  // cap 不足以放下整条数据报时，多余部分被内核丢弃且 *got == cap —— 调用方据此判"超长"。
  virtual Status RecvFrom(void* out, std::size_t cap, std::size_t* got, UdpAddress* from,
                          std::uint32_t timeout_ms) = 0;

  // 本端实际占用的端口（port = 0 绑定时由内核分配，测试与打洞信令都要它）。
  virtual std::uint16_t bound_port() const = 0;

  // 幂等关闭；关闭后 SendTo/RecvFrom 返回 IoError。
  virtual void Close() = 0;
};

// 绑定一个 UDP 端点。port = 0 时由内核分配真实端口（bound_port() 取）。
// bind_addr 传 "" 等价于 "0.0.0.0"。
Status OpenUdpSocket(const char* bind_addr, std::uint16_t port, UdpSocket** out);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_UDP_SOCKET_HPP_
