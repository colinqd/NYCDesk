// 解析 IPv4 TCP 地址：POSIX 与 Winsock 都提供 BSD 的 getaddrinfo，骨架逐行相同，
// 所以只写一份（平台侧拿到结果后各自交给 socket/bind/connect）。
//
// 为什么接口里没有 sockaddr：common 是对外不暴露平台类型的层。这里只交出
// 「一段不透明的地址字节 + 长度 + family/type/protocol」，平台侧自己 reinterpret_cast。
// 这样 listen_tcp / connect_tcp 的平台差异（REUSEADDR vs EXCLUSIVEADDRUSE、非阻塞方式、
// 错误码来源）仍然留在各自平台文件里，不产生「建连后是否回阻塞」这类伪抽象开关。

#ifndef NYCDESK_TRANSPORT_NET_BSD_HPP_
#define NYCDESK_TRANSPORT_NET_BSD_HPP_

#include <cstdint>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace transport {

// 一条已解析好的地址。bytes 是 sockaddr_storage 的等价容器（128 字节足够容纳 IPv6），
// 平台侧 `reinterpret_cast<const sockaddr*>(address.bytes)` 使用。
struct ResolvedTcp {
  alignas(16) unsigned char bytes[128] = {0};
  unsigned int length = 0;
  int family = 0;
  int type = 0;
  int protocol = 0;
};

// 解析 host:port。passive = true 用于监听绑定（AI_PASSIVE，host 可为 nullptr/空串）。
// 解析失败返回 InvalidArgument —— 调用方不需要知道是「名字不存在」还是「没有可用地址」：
// 两者对上层都是「这个地址用不了」。
Status ResolveTcpAddress(const char* host, std::uint16_t port, bool passive, ResolvedTcp* out);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_NET_BSD_HPP_
