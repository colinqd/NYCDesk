// 「这条会话到底走了哪条路」的唯一口径：方向枚举 + 一行机器可读日志的格式。
//
// 为什么从 host_runner.cpp 的匿名命名空间里搬出来（NYCD-164）：
// 这个值以前只有宿主侧打（`session_link=`，且只到 link 这一层；主控端只在打洞成功时
// 打一行 `path=udp_punched`）。两端各有一套的直接后果是复核时无法交叉确认"这次真的
// 是 UDP" —— 现场日志里宿主说 `session_link=relay`，主控端面板说"直连"，两边都各有
// 一份看起来合理的解释。
// 现在两端打的是**同一组键**（link/local/remote/rtt_ms），任何一份日志都能独立判路。

#ifndef NYCDESK_SESSION_LINK_INFO_HPP_
#define NYCDESK_SESSION_LINK_INFO_HPP_

#include <cstdint>
#include <string>

namespace nycdesk {
namespace session {

// 一条会话的三种路。kUdp 是打洞出来的可靠流（NYCD-158），与 TCP 直连不是一回事：
// 卡顿/丢包特性、NAT 生命周期、RTT 都不同，日志里必须能分开。
enum class LinkKind : std::uint8_t { kDirect = 0, kRelay = 1, kUdp = 2 };

inline const char* LinkKindName(LinkKind kind) noexcept {
  switch (kind) {
    case LinkKind::kRelay:
      return "relay";
    case LinkKind::kUdp:
      return "udp";
    case LinkKind::kDirect:
      break;
  }
  return "direct";
}

// 路的地址与 RTT。不知道的字段留空 / 0，格式化时写成 `unknown` / `0`：
// 编一个假地址比留空更糟 —— 事后拿它去核网络现场会对到错误的地方。
struct LinkFacts {
  std::string local;   // 本端 "ip:port"；空 = 不知道
  std::string remote;  // 对端 "ip:port"；空 = 不知道
  // 这条路上自己量到的 RTT。0 = 没有样本（TCP 直连/中继不由会话层测）；
  // UDP 打洞阶段每一条 ack 都是一次真实往返，所以它有值。
  std::uint32_t rtt_ms{0};
};

// 会话建立时唯一的一行（宿主与主控端共用这一份格式）：
//   session_link=udp local=192.168.110.228:50123 remote=58.58.42.170:49390 rtt_ms=37
// 判"这次到底走没走 UDP"只需要 `session_link=udp` 一个 token；地址与 RTT 是排障用的。
inline std::string FormatSessionLink(LinkKind kind, const LinkFacts& facts) {
  std::string line = std::string("session_link=") + LinkKindName(kind);
  line += " local=" + (facts.local.empty() ? std::string("unknown") : facts.local);
  line += " remote=" + (facts.remote.empty() ? std::string("unknown") : facts.remote);
  line += " rtt_ms=" + std::to_string(facts.rtt_ms);
  return line;
}

// 主控端打洞成功时的那一行（NYCD-166）：`path=udp_punched local=… remote=… rtt_ms=…`。
//
// 为什么与 `session_link=` 同一组键：真机证据要两端对得上。宿主说
// `session_link=udp local=… remote=…`，主控端只写一句 `path=udp_punched`（以前的原文）时，
// 复核只能证明"某处打通过"，不能证明"这两个地址之间通了"。键名、缺省值（unknown/0）与
// FormatSessionLink 逐字相同，避免同一份事实出现两种读法。
inline std::string FormatPunchPath(const LinkFacts& facts) {
  std::string line = "path=udp_punched";
  line += " local=" + (facts.local.empty() ? std::string("unknown") : facts.local);
  line += " remote=" + (facts.remote.empty() ? std::string("unknown") : facts.remote);
  line += " rtt_ms=" + std::to_string(facts.rtt_ms);
  return line;
}

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_LINK_INFO_HPP_
