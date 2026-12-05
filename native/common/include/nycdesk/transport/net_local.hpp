// 本机 IPv4 与前缀长度：候选竞速要判「候选与本机是否同一网段」，只比地址不够。
//
// 与 net_bsd.hpp 同一条理由与同一种形态：枚举本机网卡没有平台中立的实现
// （POSIX = getifaddrs，Winsock = GetAdaptersAddresses），而两端各写一份的代价是
// 「同一台机器在两个平台算出不同的本机地址表」—— 表现是「Windows 主控连得上、Linux 主控连不上」。
// 所以实现只写一份（net_bsd.cpp，common 里那个用 #if 分派平台头的例外），对外只交出 POD。

#ifndef NYCDESK_TRANSPORT_NET_LOCAL_HPP_
#define NYCDESK_TRANSPORT_NET_LOCAL_HPP_

#include <cstdint>
#include <vector>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace transport {

struct LocalIpv4 {
  char addr[16] = {0};  // 点分十进制
  unsigned prefix = 32; // 前缀长度（掩码里 1 的个数）
};

// 枚举**已启用**网卡上的 IPv4。回环也在内：被控端用 --advertise 127.0.0.1 做本机自测时，
// 候选就在回环上，主控端必须认得出这是「自己这台机器」。
Status EnumerateLocalIpv4(std::vector<LocalIpv4>* out);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_NET_LOCAL_HPP_
