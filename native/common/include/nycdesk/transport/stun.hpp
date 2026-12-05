// RFC 5389 STUN Binding 的**客户端**编解码（打洞前拿 srflx 用）。
//
// 为什么用标准 STUN 而不是自造一条"服务器回显来源"的消息：这条需求（NAT 前面的端点是哪个
// ip:port，以及映射行为是不是对称型）正是 STUN 存在的理由；自造消息要自己维护三端解析、
// 版本演进与互操作测试，还会让"对称 NAT × 对称 NAT 直接判死"缺少判据。
//
// 覆盖范围刻意是最小集（与服务器侧的 internal/stun 对齐）：
//   * 只发 Binding Request（无属性）；
//   * 只解 Binding Success 里的 XOR-MAPPED-ADDRESS(0x0020) 与 OTHER-ADDRESS(0x802C)；
//   * 不解 MESSAGE-INTEGRITY，不做 TURN。
//
// 与 TLS 同一条纪律：标准协议由**这一份**实现承接下来，平台层不碰它的字节。

#ifndef NYCDESK_TRANSPORT_STUN_HPP_
#define NYCDESK_TRANSPORT_STUN_HPP_

#include <cstddef>
#include <cstdint>
#include <vector>

#include "nycdesk/common/bytes.hpp"

namespace nycdesk {
namespace transport {

// 一条 Binding Request 的固定长度（20 字节头，无属性）。
inline constexpr std::size_t kStunHeaderBytes = 20;

// 事务 ID：12 字节随机，回包按它匹配（并发探测时靠它区分"这是哪一次的回包"）。
inline constexpr std::size_t kStunTransactionIdBytes = 12;

// 构造一条 Binding Request，**清空并写入** out。
// 为什么要求调用方自己给事务 ID：随机源是 crypto::RandomBytes（CSPRNG），
// 本函数保持纯函数（同样的输入给出同样的字节），才能用固定向量钉住编码。
void BuildBindingRequest(const std::uint8_t transaction_id[kStunTransactionIdBytes],
                         std::vector<std::uint8_t>* out);

// 解析结果。字段用定长数组 + 拷贝而不是 std::string：它会在打洞状态机里被频繁复制，
// 也要能在栈上判空（与 UdpAddress 同一种取舍）。
struct StunBindingResult {
  bool ok{false};
  char mapped_host[64]{};
  std::uint16_t mapped_port{0};
  // 回包里的事务 ID。调用方**必须**拿它和自己请求的那一个比：并发探测多个目标时，
  // 一条迟到的回包被当成另一个目标的答案，会把映射行为判反（锥型判成对称型就白丢一条直连）。
  std::uint8_t transaction_id[kStunTransactionIdBytes]{};
  // OTHER-ADDRESS（RFC 5780 §6.2）：服务端建议的"换这个目标再问一次"。
  // 单 IP 部署时它是同 IP、另一个端口；服务端没给（或绑在通配地址上）时 port 为 0，
  // 客户端退回"服务器端口 + 1"的约定（见 udp_punch.cpp 的映射行为探测）。
  char other_host[64]{};
  std::uint16_t other_port{0};
};

// 解析一条回包。返回 false = 不是一条可用的 Binding Success（杂包/被截断/没有映射属性）。
bool ParseBindingResponse(ByteSpan datagram, StunBindingResult* out);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_STUN_HPP_
