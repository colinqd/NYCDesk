// 被控端 register 候选地址的**纯决策逻辑**（不碰 socket / 不碰平台头）。
//
// 背景：真实 Windows 被控端默认监听 127.0.0.1，若把它原样写进 register 的
// candidate.addr，手机主控拿到后会连回自己。这里把「监听地址 / 对外公布地址」
// 的决策抽成可在单测里喂假数据的纯函数；真正的本机 IP 探测在 host/main.cpp。
//
// 本文件必须在 MinGW/MSVC 两侧都能零告警编译，所以只用 C++17 标准库。

#ifndef NYCDESK_HOST_LAN_ADDRESS_HPP_
#define NYCDESK_HOST_LAN_ADDRESS_HPP_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nycdesk {
namespace host {

// 严格解析点分十进制 IPv4（不接受前导空格、+ 号、段数不符、段值 >255）。
inline bool ParseIPv4(std::string_view text, unsigned char octets[4]) {
  if (text.empty() || text.size() > 15) {
    return false;
  }
  int values[4] = {0, 0, 0, 0};
  int count = 0;
  std::size_t start = 0;
  for (std::size_t index = 0; index <= text.size(); ++index) {
    if (index != text.size() && text[index] != '.') {
      continue;
    }
    if (count >= 4 || index == start || index - start > 3) {
      return false;
    }
    int value = 0;
    for (std::size_t digit = start; digit < index; ++digit) {
      if (text[digit] < '0' || text[digit] > '9') {
        return false;
      }
      value = value * 10 + (text[digit] - '0');
    }
    if (value > 255) {
      return false;
    }
    values[count++] = value;
    start = index + 1;
  }
  if (count != 4) {
    return false;
  }
  for (int index = 0; index < 4; ++index) {
    octets[index] = static_cast<unsigned char>(values[index]);
  }
  return true;
}

// 127.0.0.0/8 与 IPv6 回环：只能给本机自连用，绝不作为远端候选公布。
inline bool IsLoopbackAddress(std::string_view text) {
  if (text == "::1" || text == "localhost" || text == "ip6-localhost") {
    return true;
  }
  unsigned char octets[4]{};
  return ParseIPv4(text, octets) && octets[0] == 127;
}

// 通配监听地址本身不可作为候选（客户端会连到它自己的 0.0.0.0）。
inline bool IsWildcardAddress(std::string_view text) {
  return text.empty() || text == "0.0.0.0" || text == "::";
}

namespace detail {

// 分数越高越适合作为对端可达的候选：192.168.* > 10.* > 172.16-31.* > 其它公网地址。
// 返回 -1 表示不可用（回环 / 未指定 / 链路本地 / 组播 / 非法文本）。
inline int AddressScore(std::string_view text) {
  unsigned char a[4]{};
  if (!ParseIPv4(text, a)) {
    return -1;
  }
  if (a[0] == 127 || (a[0] == 0 && a[1] == 0 && a[2] == 0 && a[3] == 0)) {
    return -1;
  }
  if (a[0] == 169 && a[1] == 254) {  // APIPA：没有 DHCP 时的假地址
    return -1;
  }
  if (a[0] >= 224) {  // 组播 / 保留
    return -1;
  }
  if (a[0] == 192 && a[1] == 168) {
    return 3;
  }
  if (a[0] == 10) {
    return 2;
  }
  if (a[0] == 172 && a[1] >= 16 && a[1] <= 31) {
    return 1;
  }
  return 0;
}

}  // namespace detail

// 从一组本机 IPv4 中挑最适合对外公布的地址；全部不可用时返回空串。
inline std::string SelectLanIPv4(const std::vector<std::string>& addresses) {
  std::string best;
  int best_score = -1;
  for (const std::string& address : addresses) {
    const int score = detail::AddressScore(address);
    if (score > best_score) {
      best_score = score;
      best = address;
    }
  }
  return best;
}

// register 候选地址的决策结果。
struct CandidateAddressPlan {
  std::string candidate_addr;             // 写进 register 的 candidate.addr（纯 host）
  std::uint16_t candidate_port{0};        // 0 = 未指定，登记时沿用监听端口
  std::string listen_addr;                // 传给 RunHost 的 bind_addr
  bool needs_explicit_advertise{false};   // 通配监听且探测不到 LAN IP
  // 非空 = 用户输入非法，调用方必须**报错退出**而不是退回默认值：
  // 悄悄忽略一个打错的 --advertise，会让被控端登记一个连不上的候选，
  // 而现场表现只是「手机连不上」，没人会想到是启动参数被吃了。
  std::string error;
};

// 纯决策：显式 --advertise 优先（包括显式 127.0.0.1 的回环自测）；
// 没给时优先用探测到的 LAN IPv4；候选是对端可达地址而监听仍在回环时，
// 自动把监听切到 0.0.0.0，否则「公布 LAN IP 但只听 127.0.0.1」仍然连不上。
inline CandidateAddressPlan PlanCandidateAddress(std::string_view bind_addr,
                                                 std::string_view advertise_addr,
                                                 const std::vector<std::string>& local_ipv4) {
  CandidateAddressPlan plan;
  plan.listen_addr = std::string(bind_addr);
  const bool wildcard = IsWildcardAddress(bind_addr);
  const bool loopback = IsLoopbackAddress(bind_addr);

  if (!advertise_addr.empty()) {
    // 用户显式指定就是权威：--advertise 127.0.0.1 保留为回环测试入口。
    // 地址里可以带端口（`1.2.3.4:8443`），那是**登记端口的覆盖值**：走中继/隧道时，
    // 被控端的可达入口不是它的监听端口。端口必须拆出来单独登记——整串当地址会让
    // 主控端解析出 "1.2.3.4:8443" 这样的「带冒号的 host」，连包都发不出去。
    const std::size_t first_colon = advertise_addr.find(':');
    const std::size_t last_colon = advertise_addr.rfind(':');
    if (first_colon != std::string_view::npos && first_colon == last_colon) {
      const std::string_view host = advertise_addr.substr(0, first_colon);
      const std::string_view port_text = advertise_addr.substr(first_colon + 1);
      // 只认 1..5 位纯十进制：`+8443`、` 8443`、`0x1f` 都不算「用户写对了」。
      bool digits = !port_text.empty() && port_text.size() <= 5;
      unsigned long value = 0;
      for (const char c : port_text) {
        if (c < '0' || c > '9') {
          digits = false;
          break;
        }
        value = value * 10 + static_cast<unsigned long>(c - '0');
      }
      if (host.empty() || !digits || value == 0 || value > 65535) {
        plan.error = "无效的 --advertise '" + std::string(advertise_addr) +
                     "'：端口必须是 1..65535 的十进制（形如 1.2.3.4:8443）；不带端口则沿用监听端口";
        return plan;
      }
      plan.candidate_addr = std::string(host);
      plan.candidate_port = static_cast<std::uint16_t>(value);
    } else {
      // 多个冒号 = IPv6 字面量。暂不支持（方括号解析半吊子比不支持更危险），
      // 原样透传并在 --help 里写明。
      plan.candidate_addr = std::string(advertise_addr);
    }
  } else {
    const std::string lan = SelectLanIPv4(local_ipv4);
    if (!lan.empty()) {
      plan.candidate_addr = lan;
    } else if (!wildcard && !loopback) {
      // 已绑定到具体地址：它本身就是可达候选（即使不是 RFC1918）。
      plan.candidate_addr = std::string(bind_addr);
    } else if (wildcard) {
      plan.needs_explicit_advertise = true;
    } else {
      // 回环监听且机器上没有任何 LAN IPv4：保持回环候选（本机自测）。
      plan.candidate_addr = std::string(bind_addr);
    }
  }

  if (!plan.candidate_addr.empty() && !IsLoopbackAddress(plan.candidate_addr) && loopback) {
    plan.listen_addr = "0.0.0.0";
  }
  return plan;
}

}  // namespace host
}  // namespace nycdesk

#endif  // NYCDESK_HOST_LAN_ADDRESS_HPP_
