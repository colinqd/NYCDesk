// getaddrinfo 的唯一实现（POSIX / Winsock 同源）。
//
// 本文件是 common 里第三个（也是最后一个）用 `#if` 分派平台头的例外 —— 前两个是
// crypto/random.cpp（系统 CSPRNG）与 crypto/secure_file.cpp（文件 ACL/原子替换）。
// 理由相同：这件事**没有平台中立的实现**，而两端各写一份的代价是「同一段解析骨架
// 维护两处」，其中一处改了 flags 另一处没改，表现是「某个地址在 Linux 上能连、
// Windows 上连不上」—— 排查方向会先跑到网络配置去。
//
// 对外接口只交出 POD（见 net_bsd.hpp），平台类型不出这个文件。

#include "nycdesk/transport/net_bsd.hpp"

#include "nycdesk/transport/net_local.hpp"

#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

namespace nycdesk {
namespace transport {

namespace {

// TCP 与 UDP 共用同一段 getaddrinfo 骨架（只有 socktype/protocol 不同）。
// 抽成函数而不是复制两份：flags 改一处漏一处，症状是「某个地址在一个协议上通、另一个不通」。
Status ResolveAddress(const char* host, std::uint16_t port, bool passive, int sock_type, int protocol,
                      ResolvedTcp* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = sock_type;
  hints.ai_protocol = protocol;
  hints.ai_flags = passive ? AI_PASSIVE : 0;
  addrinfo* found = nullptr;
  char service[8] = {0};
  std::snprintf(service, sizeof(service), "%u", static_cast<unsigned>(port));
  if (::getaddrinfo(host, service, &hints, &found) != 0 || found == nullptr) {
    return Status::InvalidArgument;
  }
  if (found->ai_addrlen > sizeof(out->bytes)) {
    ::freeaddrinfo(found);
    return Status::InvalidArgument;
  }
  std::memset(out->bytes, 0, sizeof(out->bytes));
  std::memcpy(out->bytes, found->ai_addr, found->ai_addrlen);
  out->length = static_cast<unsigned int>(found->ai_addrlen);
  out->family = found->ai_family;
  out->type = found->ai_socktype;
  out->protocol = found->ai_protocol;
  ::freeaddrinfo(found);
  return Status::Ok;
}

}  // namespace

Status ResolveTcpAddress(const char* host, std::uint16_t port, bool passive, ResolvedTcp* out) {
  return ResolveAddress(host, port, passive, SOCK_STREAM, IPPROTO_TCP, out);
}

Status ResolveUdpAddress(const char* host, std::uint16_t port, bool passive, ResolvedTcp* out) {
  return ResolveAddress(host, port, passive, SOCK_DGRAM, IPPROTO_UDP, out);
}

Status EnumerateLocalIpv4(std::vector<LocalIpv4>* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  out->clear();
#if defined(_WIN32)
  static std::once_flag once;
  std::call_once(once, [] {
    WSADATA data{};
    (void)::WSAStartup(MAKEWORD(2, 2), &data);
  });
  ULONG size = 16 * 1024;
  std::vector<char> buffer(size);
  auto* addresses = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
  const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  if (::GetAdaptersAddresses(AF_INET, flags, nullptr, addresses, &size) != NO_ERROR) {
    return Status::IoError;
  }
  for (auto* adapter = addresses; adapter != nullptr; adapter = adapter->Next) {
    if (adapter->OperStatus != IfOperStatusUp) {
      continue;
    }
    for (auto* unicast = adapter->FirstUnicastAddress; unicast != nullptr;
         unicast = unicast->Next) {
      if (unicast->Address.lpSockaddr == nullptr ||
          unicast->Address.lpSockaddr->sa_family != AF_INET) {
        continue;
      }
      const sockaddr_in* address = reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr);
      LocalIpv4 entry;
      if (::inet_ntop(AF_INET, &address->sin_addr, entry.addr, sizeof(entry.addr)) == nullptr) {
        continue;
      }
      entry.prefix = unicast->OnLinkPrefixLength;
      out->push_back(entry);
    }
  }
  return Status::Ok;
#else
  ifaddrs* list = nullptr;
  if (::getifaddrs(&list) != 0) {
    return Status::IoError;
  }
  for (ifaddrs* entry = list; entry != nullptr; entry = entry->ifa_next) {
    if (entry->ifa_addr == nullptr || entry->ifa_addr->sa_family != AF_INET ||
        entry->ifa_netmask == nullptr) {
      continue;
    }
    const sockaddr_in* address = reinterpret_cast<const sockaddr_in*>(entry->ifa_addr);
    const sockaddr_in* mask = reinterpret_cast<const sockaddr_in*>(entry->ifa_netmask);
    LocalIpv4 local;
    if (::inet_ntop(AF_INET, &address->sin_addr, local.addr, sizeof(local.addr)) == nullptr) {
      continue;
    }
    const std::uint32_t bits = ntohl(mask->sin_addr.s_addr);
    unsigned prefix = 0;
    for (std::uint32_t remaining = bits; remaining != 0; remaining &= (remaining - 1)) {
      ++prefix;
    }
    local.prefix = prefix;
    out->push_back(local);
  }
  ::freeifaddrs(list);
  return Status::Ok;
#endif
}

}  // namespace transport
}  // namespace nycdesk
