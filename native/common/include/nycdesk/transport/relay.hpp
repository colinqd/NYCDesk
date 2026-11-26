// 中继（relay）客户端传输：先向中继拨号并完成票据前导，再在这条流上做会话 TLS。
//
// 为什么这条路径要单独成层而不是塞进 DialSession：直连与中继的差别不在"多拨一次"，
// 而在**谁先说话**。直连是 TCP 之后立刻 TLS；中继是 TCP 之后先说四行控制面
// （票据鉴权 + 配对），配上了才轮到 TLS 握手。把它塞进 DialSession 会让"会话 TLS"
// 这个组件认识中继协议 —— 中继协议不属于会话，它是部署形态。
//
// 纪律（与本项目其它传输契约一致）：
//   * 本文件只声明，实现里不出现任何平台头（Windows.h / X11）；
//   * 会话 TLS 仍是**端到端**的：中继只搬字节，也看不到明文；
//   * 票据是**一次性**的，所以中继会话不能透明重连 —— 断链后必须重新向信令服务
//     申请授权。这是有意的：能自己重连的票据等价于长期凭据。

#ifndef NYCDESK_TRANSPORT_RELAY_HPP_
#define NYCDESK_TRANSPORT_RELAY_HPP_

#include <cstdint>
#include <string>
#include <string_view>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/session_tls.hpp"

namespace nycdesk {
namespace transport {

// 一次中继接入的全部参数（由信令服务的 105 授权填充）。
struct RelayEndpoint {
  char host[64]{""};
  std::uint16_t port{0};
  // 票据（base64url 点号分隔，见 server/signaling/internal/relaytoken）。
  std::string token;
  std::string session_id;
  // "host" / "viewer"：中继按（session_id, role）配对，角色必须与票据里的一致。
  std::string role;
  std::uint32_t timeout_ms{5000};

  bool configured() const { return port != 0 && host[0] != '\0'; }
};

// 前导行：`NYCDESK-RELAY/1 <role> <session_id> <token>\n`。
std::string FormatRelayPrelude(const RelayEndpoint& endpoint);

// 中继应答行（控制面，一行一消息）。
enum class RelayReplyKind : std::uint8_t {
  Ok = 0,      // "OK <session_id>"：鉴权通过，等对端
  Paired = 1,  // "PAIRED"：对端已到，之后是纯字节
  Error = 2,   // "ERR <reason>"：拒绝原因（bad_token / expired / replay / ...）
  Unknown = 3,
};

struct RelayReply {
  RelayReplyKind kind{RelayReplyKind::Unknown};
  // Ok 时是 session_id；Error 时是拒绝原因。两者都不含票据内容。
  std::string detail;
};

RelayReply ParseRelayReply(std::string_view line);

// 拨号 + 前导握手。成功时 *out 是一条**已配对、未加密**的流（调用方在其上做会话 TLS）。
// 失败时 *out 保持 nullptr，error_reason（非空）填入拒绝原因，便于日志与脚本断言。
Status DialRelay(const RelayEndpoint& endpoint, Socket** out, std::string* error_reason = nullptr);

// 「直连或中继」的唯一建链入口：relay.configured() 时先过票据前导，再在流上做会话 TLS。
//
// 为什么要收成一个函数：CLI 有两条建链路径（RunClient 的通道、RunInputMode 的通道），
// 各写一遍的后果是"某一条忘了走中继"——那正是本次 e2e 第一版踩到的坑（输入模式直连了
// 候选地址，端到端看起来像中继没生效）。
Status DialSessionOrRelay(const Endpoint& endpoint, const RelayEndpoint& relay, const SessionTlsConfig& tls,
                         std::uint32_t timeout_ms, Socket** out);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_RELAY_HPP_
