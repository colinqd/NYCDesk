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
#include <functional>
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
  // TCP 拨号与读 OK 的预算（票据鉴权那一段）。
  std::uint32_t timeout_ms{5000};
  // 票据过期时刻（Unix 毫秒，来自 signaling.relay 的 expires_at_ms；0 = 不知道）。
  //
  // 它是「等对端」这件事**唯一**的权威上界：票过期了中继一定拒，所以在那之前放弃
  // 任何等待都是自己跟自己抢。COL-248 之前这里是拍脑袋的 7 秒，于是宿主 7 秒放弃、
  // 主控端 8 秒才到，一条本来能成的路径被判死。
  std::uint64_t expires_at_ms{0};
  // 等 PAIRED 的预算（毫秒；0 = 由 expires_at_ms 推导，见 RelayPairBudgetMs）。
  //
  // 为什么留一个显式口：单测要复现"旧口径 7 秒"与"新口径"的差别，而那个差别只有
  // 在同一张票、同一个假中继上跑两遍才说得清。生产路径永远留 0。
  std::uint32_t pair_budget_ms{0};

  bool configured() const { return port != 0 && host[0] != '\0'; }
};

// 等 PAIRED 的预算。优先级：显式 pair_budget_ms → 票据剩余 − 5 秒 → 7 秒（老口径）。
//
// 为什么留 5 秒余量：票据过期之后中继一定拒，而这 5 秒是给"配上之后的会话 TLS 与
// 第一条业务消息"的 —— 掐着过期时刻去握手，等于把成功建链留给一次必然的拒绝。
// 票据已经不足 5 秒时返回 0：这一刻就没有可等的时间，立即失败比再等一轮诚实。
std::uint32_t RelayPairBudgetMs(const RelayEndpoint& endpoint);

// 票据还剩多少毫秒（负数 = 已过期；0 = 这张票没带 expires_at_ms）。
// 只用于日志与排障：判定永远走 RelayPairBudgetMs。
std::int64_t RelayTicketLeftMs(const RelayEndpoint& endpoint);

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

// 第一步：TCP + 票据前导，读到 `OK` 为止（预算 = endpoint.timeout_ms）。
//
// 成功时 *out 是一条**已鉴权、还没配对**的流，*pending 带回已经读到但还没解析的字节
// （OK 与 PAIRED 是两条独立的写，TCP 可能把它们并进同一次读 —— 丢掉 pending 会让
// 后到的那行永远读不到，而中继那边已经认为配上了）。
//
// 为什么要拆成两步：第二步的预算现在是由票据寿命决定的（可达几十秒），而宿主的等会话
// 循环**每一拍**都得看一眼直连与打洞。一个阻塞几十秒的 DialRelay 会让这两条腿在整段
// 时间里无人照看 —— 那正是 COL-243 那种"两条路都死、界面还在转"的形态。
Status DialRelayAuth(const RelayEndpoint& endpoint, Socket** out, std::string* pending,
                     std::string* error_reason = nullptr);

enum class RelayPairPoll : std::uint8_t {
  Paired = 0,    // 收到 PAIRED：这条流从此是纯字节
  Waiting = 1,   // 这一刻还没来（不是错误）
  Failed = 2,    // 流断了 / 预算耗尽（error_reason 给原因）
  Rejected = 3,  // 中继明确回了 ERROR（票被拒：replay / superseded / expired）
};

// 第二步：问一次「配上了没有」。每次只阻塞一个 250ms 的读超时，所以调用方可以在
// 两次之间继续轮询别的腿 —— 这正是「等对端」不该由本地计时器说了算的那一半。
RelayPairPoll PollRelayPaired(Socket& socket, std::string* pending,
                              std::string* error_reason = nullptr);

// 「直连或中继」的唯一建链入口：relay.configured() 时先过票据前导，再在流上做会话 TLS。
//
// 为什么要收成一个函数：CLI 有两条建链路径（RunClient 的通道、RunInputMode 的通道），
// 各写一遍的后果是"某一条忘了走中继"——那正是本次 e2e 第一版踩到的坑（输入模式直连了
// 候选地址，端到端看起来像中继没生效）。
// info 非空时写入本次建链的协商版本与对端 SPKI（失败路径也写对端 SPKI：见 DialTls 的同名出参）。
Status DialSessionOrRelay(const Endpoint& endpoint, const RelayEndpoint& relay, const SessionTlsConfig& tls,
                         std::uint32_t timeout_ms, Socket** out, SessionTlsInfo* info = nullptr);

// ---- 重新授权（断链之后） ----
//
// 票据是一次性的，所以"重连"必须换一张新票：拿旧票重拨会被中继以 replay/superseded 拒。
// 刷新动作由壳注入（只有壳知道信令客户端与配对码/session_id），common 不碰信令协议。
using RelayRefreshFn = std::function<Status(RelayEndpoint*)>;

// 重新授权的预算。两个上限都必需：
//   * max_attempts 防"无限重连"；
//   * total_budget_ms 防"每次都快失败所以次数上限永远到不了"（信号空档期就是这样）。
struct RelayRetryPolicy {
  std::uint32_t max_attempts{4};
  std::uint64_t total_budget_ms{30000};
  // 退避从 base 开始逐次翻倍，封顶 max_backoff_ms。
  std::uint32_t base_backoff_ms{200};
  std::uint32_t max_backoff_ms{2000};
};

// 拨中继；失败就刷新票据再试，直到成功或预算用尽（用尽返回最后一次的状态并留下
// `relay_reauth=failed attempts=…` 一行，调用方据此明确报错，而不是静默死循环）。
// refresh 为空时退化成"只拨一次"（首次建链就是这样：那时还没有可刷新的授权）。
Status DialRelayWithRefresh(RelayEndpoint* relay, const RelayRefreshFn& refresh, const RelayRetryPolicy& policy,
                            Socket** out, std::string* error_reason = nullptr);

// 这类失败可以重连：只认链路层抖动。票据被拒（replay/superseded/expired）、pin 不匹配、
// 证书非法都**不**在其中 —— NYCD-34 的教训是重试循环会把安全错误洗成"连接超时"，用户最终
// 看到的就成了"请重试"。新增错误码默认不可重试（白名单，不是黑名单）。
bool IsRelayRetryable(Status status);

// 直连或中继，且中继模式下带重新授权。tls/endpoint 对中继模式只用到 target_name。
Status DialSessionWithRefresh(const Endpoint& endpoint, RelayEndpoint* relay, const RelayRefreshFn& refresh,
                              const RelayRetryPolicy& policy, const SessionTlsConfig& tls,
                              std::uint32_t timeout_ms, Socket** out, SessionTlsInfo* info = nullptr);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_RELAY_HPP_
