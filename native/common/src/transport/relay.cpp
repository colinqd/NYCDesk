// DialRelay：拨中继 + 票据前导握手。
//
// 这一段是"谁先说话"的差别所在：TCP 建起来之后，先发四行控制面，等到 PAIRED 才算
// 这条流可用。之后它跟一条普通直连 TCP 没有任何区别 —— 会话 TLS 在它之上端到端完成。
//
// 失败处置：中继的 ERR 行带的是**枚举原因**（bad_token / expired / replay / role_taken …），
// 这里原样带回给调用方并打一行 `relay_prelude=failed reason=<code>`。不把原因映射成
// Status 枚举：Status 只有一个笼统的 IoError，把它们压成同一个值会让"票过期"和"网络不通"
// 在日志里无法区分 —— 而这两件事的处置完全相反（重新申请 vs 检查网络）。

#include "nycdesk/transport/relay.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/session_tls.hpp"

namespace nycdesk {
namespace transport {
namespace {

constexpr std::uint32_t kPreludePollMs = 250;
constexpr int kPreludeMaxLines = 8;

// 换事件驱动之前的口径：等 PAIRED 7 秒。留作**没有票据寿命**时的兜底，也让单测能把
// 新旧两种口径放在同一张票上对比（见 RelayPairBudgetMs）。
constexpr std::uint32_t kLegacyPairBudgetMs = 7000;
// 票据过期前留出的余量：过期之后中继一定拒，而这 5 秒是给"配上之后的会话 TLS"的。
constexpr std::uint64_t kPairWindowMarginMs = 5000;

// 墙钟毫秒，只用于算票据剩余与打日志。判定不读系统时钟（票据的过期是服务器给的绝对值）。
std::uint64_t WallClockMs() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

std::uint64_t SteadyMs() {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count());
}

// 读一行（不含换行符）。带超时语义：Timeout 是"还没到"，IoError 才是断链。
//
// pending 必须由调用方跨轮持有：中继的 OK 与 PAIRED 是**两条独立的写**，但 TCP 可能把
// 它们并进一个读；如果每轮都从空缓冲开始，第二行就会被当成"还没到"丢掉，然后一直等到
// 对端超时断开 —— 表现是中继明明 PAIRED 了，本端却报 phase=read 失败。票据代数重发让
// 两端配对更快，这条竞态因此从"偶尔"变成"每次"。
Status ReadLine(Socket& socket, std::string* pending, std::string* line) {
  char chunk[256];
  for (;;) {
    const std::size_t newline = pending->find('\n');
    if (newline != std::string::npos) {
      line->assign(*pending, 0, newline);
      pending->erase(0, newline + 1);
      if (!line->empty() && line->back() == '\r') {
        line->pop_back();
      }
      return Status::Ok;
    }
    if (pending->size() > 4096u) {
      // 中继的应答行最长也就几十字节；长过这个数说明对面不是中继。
      return Status::Internal;
    }
    std::size_t got = 0;
    const Status status = socket.Recv(chunk, sizeof(chunk), &got);
    if (status == Status::Timeout) {
      return Status::Timeout;
    }
    if (!IsOk(status)) {
      return status;
    }
    pending->append(chunk, got);
  }
}

}  // namespace

std::int64_t RelayTicketLeftMs(const RelayEndpoint& endpoint) {
  if (endpoint.expires_at_ms == 0) {
    return 0;  // 这张票没带过期时刻：不知道，不是"已过期"
  }
  const std::uint64_t now = WallClockMs();
  if (endpoint.expires_at_ms <= now) {
    return -static_cast<std::int64_t>(now - endpoint.expires_at_ms);
  }
  return static_cast<std::int64_t>(endpoint.expires_at_ms - now);
}

std::uint32_t RelayPairBudgetMs(const RelayEndpoint& endpoint) {
  if (endpoint.pair_budget_ms != 0) {
    return endpoint.pair_budget_ms;
  }
  if (endpoint.expires_at_ms == 0) {
    return kLegacyPairBudgetMs;
  }
  const std::int64_t left = RelayTicketLeftMs(endpoint);
  if (left <= 0) {
    return 0;
  }
  const std::uint64_t usable = static_cast<std::uint64_t>(left);
  if (usable <= kPairWindowMarginMs) {
    return 0;
  }
  return static_cast<std::uint32_t>(usable - kPairWindowMarginMs);
}

Status DialRelayAuth(const RelayEndpoint& endpoint, Socket** out, std::string* pending,
                     std::string* error_reason) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (!endpoint.configured() || endpoint.token.empty() || endpoint.session_id.empty() || endpoint.role.empty()) {
    return Status::InvalidArgument;
  }

  Socket* raw = nullptr;
  Endpoint target{};
  const std::size_t host_length = std::string_view(endpoint.host).size();
  const std::size_t copy_length = host_length < sizeof(target.host) - 1 ? host_length : sizeof(target.host) - 1;
  std::memcpy(target.host, endpoint.host, copy_length);
  target.host[copy_length] = 0;
  target.port = endpoint.port;

  const std::uint32_t timeout_ms = endpoint.timeout_ms == 0 ? 5000u : endpoint.timeout_ms;
  const Status dialed = Dial(target, timeout_ms, &raw);
  if (!IsOk(dialed) || raw == nullptr) {
    std::printf("relay_dial=failed phase=tcp peer=%s:%u\n", endpoint.host, static_cast<unsigned>(endpoint.port));
    std::fflush(stdout);
    return IsOk(dialed) ? Status::IoError : dialed;
  }
  std::unique_ptr<Socket> socket(raw);
  (void)socket->SetTimeout(kPreludePollMs, timeout_ms);
  (void)socket->SetNoDelay(true);

  const std::string prelude = FormatRelayPrelude(endpoint);
  const Status wrote = socket->Send(MakeSpan(reinterpret_cast<const std::uint8_t*>(prelude.data()), prelude.size()));
  if (!IsOk(wrote)) {
    socket->Close();
    std::printf("relay_dial=failed phase=write\n");
    std::fflush(stdout);
    return wrote;
  }

  // 只等 `OK`：`PAIRED` 可能晚几十秒（对端还没来），而等它不该占着这条线程。
  // 预算按 timeout_ms 换算成轮数：Socket 只暴露相对超时，不在这里读时钟语义等价。
  bool authenticated = false;
  const int max_polls = static_cast<int>(timeout_ms / kPreludePollMs) + 1;
  std::string buffered;
  for (int polls = 0; polls < max_polls && !authenticated; ++polls) {
    std::string line;
    const Status read = ReadLine(*socket, &buffered, &line);
    if (read == Status::Timeout) {
      continue;
    }
    if (!IsOk(read)) {
      socket->Close();
      std::printf("relay_dial=failed phase=read status=%s\n", StatusName(read));
      std::fflush(stdout);
      return read;
    }
    const RelayReply reply = ParseRelayReply(line);
    switch (reply.kind) {
      case RelayReplyKind::Ok:
        authenticated = true;
        break;
      case RelayReplyKind::Paired:
        // 对端在鉴权的同一个读里就已经到了：分不清先来后到也没关系 —— 下一步照样认。
        break;
      case RelayReplyKind::Error:
        socket->Close();
        if (error_reason != nullptr) {
          *error_reason = reply.detail;
        }
        std::printf("relay_prelude=failed reason=%s role=%s\n", reply.detail.c_str(), endpoint.role.c_str());
        std::fflush(stdout);
        // 中继明确说「这张票不行」（replay / superseded / expired）。这不是链路抖动：
        // 报成 IoError 会让重试循环换张票再试，把「凭据被拒」洗成「连接超时」。
        return Status::RelayTicketRejected;
      case RelayReplyKind::Unknown:
        // 不认识的行直接丢弃并继续读：中继可能在某次升级里多发一行说明，
        // 但"看不懂就失败"会让小幅演进变成硬中断。
        break;
    }
  }

  if (!authenticated) {
    socket->Close();
    if (error_reason != nullptr) {
      *error_reason = "auth_timeout";
    }
    std::printf("relay_prelude=failed reason=auth_timeout role=%s\n", endpoint.role.c_str());
    std::fflush(stdout);
    return Status::Timeout;
  }

  if (pending != nullptr) {
    // 已经读进缓冲但还没解析的字节必须交回调用方：OK 与 PAIRED 会被 TCP 并成一次读，
    // 丢掉它们等于让"对端已到"永久丢失（中继认为配上了，本端却一直等到预算耗尽）。
    *pending = buffered;
  }
  *out = socket.release();
  return Status::Ok;
}

RelayPairPoll PollRelayPaired(Socket& socket, std::string* pending, std::string* error_reason) {
  std::string local;
  std::string* buffer = pending == nullptr ? &local : pending;
  // 一轮里把当前可读的行全读完：中继可能先写 OK 再写 PAIRED，两条都在缓冲里。
  for (int lines = 0; lines < kPreludeMaxLines; ++lines) {
    std::string line;
    const Status read = ReadLine(socket, buffer, &line);
    if (read == Status::Timeout) {
      return RelayPairPoll::Waiting;
    }
    if (!IsOk(read)) {
      if (error_reason != nullptr) {
        *error_reason = "closed";
      }
      return RelayPairPoll::Failed;
    }
    const RelayReply reply = ParseRelayReply(line);
    if (reply.kind == RelayReplyKind::Paired) {
      return RelayPairPoll::Paired;
    }
    if (reply.kind == RelayReplyKind::Error) {
      if (error_reason != nullptr) {
        *error_reason = reply.detail;
      }
      std::printf("relay_prelude=failed reason=%s\n", reply.detail.c_str());
      std::fflush(stdout);
      // 与「预算耗尽」分开：那是等不到对端（可重试），这是凭据被拒（重试必然 replay）。
      return RelayPairPoll::Rejected;
    }
    // Ok（重复的鉴权行）与 Unknown（中继多发的一行说明）都不改变判定，继续读。
  }
  return RelayPairPoll::Waiting;
}

// 一步到底的版本：给"没有别的腿要照看"的调用方（CLI 建链、重新授权）。
Status DialRelay(const RelayEndpoint& endpoint, Socket** out, std::string* error_reason) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  Socket* raw = nullptr;
  std::string pending;
  std::string reason;
  const Status authed = DialRelayAuth(endpoint, &raw, &pending, &reason);
  if (!IsOk(authed) || raw == nullptr) {
    if (error_reason != nullptr) {
      *error_reason = reason;
    }
    return authed;
  }
  std::unique_ptr<Socket> socket(raw);

  const std::uint32_t budget_ms = RelayPairBudgetMs(endpoint);
  const std::uint64_t began = SteadyMs();
  RelayPairPoll poll = RelayPairPoll::Waiting;
  for (;;) {
    poll = PollRelayPaired(*socket, &pending, &reason);
    if (poll != RelayPairPoll::Waiting) {
      break;
    }
    if (SteadyMs() - began >= budget_ms) {
      poll = RelayPairPoll::Failed;
      reason = "pair_timeout";
      break;
    }
  }

  const std::uint64_t waited = SteadyMs() - began;
  // 一行说清这次等了对端多久、票据还剩多少、对端到底来了没有（COL-248 的判据行）。
  // ticket_left_ms 用墙钟算，只用于排障：判定已经由上面的预算完成。
  std::printf("relay_wait ms=%llu ticket_left_ms=%lld peer_arrived=%d budget_ms=%u outcome=%s role=%s\n",
              static_cast<unsigned long long>(waited), static_cast<long long>(RelayTicketLeftMs(endpoint)),
              poll == RelayPairPoll::Paired ? 1 : 0, static_cast<unsigned>(budget_ms),
              poll == RelayPairPoll::Paired ? "paired" : reason.c_str(), endpoint.role.c_str());
  std::fflush(stdout);

  if (poll != RelayPairPoll::Paired) {
    socket->Close();
    if (error_reason != nullptr) {
      *error_reason = reason.empty() ? "pair_timeout" : reason;
    }
    // 中继回 ERROR（票被拒）与「等不到对端」是两件事：前者重试必然 replay，后者可以再等。
    return poll == RelayPairPoll::Rejected ? Status::RelayTicketRejected : Status::Timeout;
  }

  (void)socket->SetTimeout(5000, 30000);
  std::printf("relay_prelude=pairing_done role=%s session=%s peer=%s:%u\n", endpoint.role.c_str(),
              endpoint.session_id.c_str(), endpoint.host, static_cast<unsigned>(endpoint.port));
  // 票据内容不进日志：它是一次性凭据，写进日志等于把"再连一次"的能力留在磁盘上。
  std::fflush(stdout);
  *out = socket.release();
  return Status::Ok;
}

bool IsRelayRetryable(Status status) {
  return status == Status::IoError || status == Status::Timeout;
}

Status DialRelayWithRefresh(RelayEndpoint* relay, const RelayRefreshFn& refresh, const RelayRetryPolicy& policy,
                            Socket** out, std::string* error_reason) {
  if (relay == nullptr || out == nullptr) {
    return Status::InvalidArgument;
  }
  const auto started = std::chrono::steady_clock::now();
  std::uint32_t attempts = 0;
  std::uint32_t backoff_ms = policy.base_backoff_ms;
  for (;;) {
    ++attempts;
    std::string reason;
    const Status status = DialRelay(*relay, out, &reason);
    if (IsOk(status) && *out != nullptr) {
      if (attempts > 1) {
        std::printf("relay_reauth=recovered attempts=%u\n", attempts);
        std::fflush(stdout);
      }
      return Status::Ok;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    const bool budget_left = static_cast<std::uint64_t>(elapsed) < policy.total_budget_ms;
    // 白名单：只有链路抖动（IoError / Timeout）值得换票重试。票据被拒、pin 不匹配、证书链
    // 不完整都在白名单之外 —— 重试一万次也不会变对，而重试会把「凭据/身份被拒」洗成
    // 「连接超时」（NYCD-34 的教训，这里只是换了个入口）。
    if (!IsRelayRetryable(status)) {
      if (error_reason != nullptr) {
        *error_reason = reason;
      }
      std::printf("relay_reauth=failed attempts=%u elapsed_ms=%lld budget_ms=%llu reason=%s status=%s\n",
                  attempts, static_cast<long long>(elapsed),
                  static_cast<unsigned long long>(policy.total_budget_ms),
                  reason.empty() ? "dial_failed" : reason.c_str(), StatusName(status));
      std::fflush(stdout);
      return status;
    }
    // refresh 为空 = 没有可换的票（首次建链）。这时重试同一张票没有意义：
    // 中继对一次性票据的第二次使用一定是 replay，重试只会把原因搅浑。
    if (refresh == nullptr || attempts >= policy.max_attempts || !budget_left) {
      if (error_reason != nullptr) {
        *error_reason = reason;
      }
      // 这一行是"没有静默死循环"的证据：次数与耗时都打出来，脚本可直接断言。
      std::printf("relay_reauth=failed attempts=%u elapsed_ms=%lld budget_ms=%llu reason=%s\n", attempts,
                  static_cast<long long>(elapsed), static_cast<unsigned long long>(policy.total_budget_ms),
                  reason.empty() ? "dial_failed" : reason.c_str());
      std::fflush(stdout);
      return IsOk(status) ? Status::IoError : status;
    }
    std::printf("relay_reauth attempt=%u reason=%s waiting_ms=%u\n", attempts,
                reason.empty() ? "dial_failed" : reason.c_str(), backoff_ms);
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(backoff_ms));
    backoff_ms = backoff_ms * 2 > policy.max_backoff_ms ? policy.max_backoff_ms : backoff_ms * 2;
    // 换票：旧票已经不能再用（一次性的，且新票会把它按代数作废）。
    const Status refreshed = refresh(relay);
    if (!IsOk(refreshed)) {
      std::printf("relay_reauth=failed attempts=%u reason=refresh_failed\n", attempts);
      std::fflush(stdout);
      return refreshed;
    }
  }
}

Status DialSessionWithRefresh(const Endpoint& endpoint, RelayEndpoint* relay, const RelayRefreshFn& refresh,
                              const RelayRetryPolicy& policy, const SessionTlsConfig& tls,
                              std::uint32_t timeout_ms, Socket** out, SessionTlsInfo* info) {
  if (relay == nullptr || out == nullptr) {
    return Status::InvalidArgument;
  }
  if (!relay->configured()) {
    return DialSession(endpoint, tls, timeout_ms, out, info);
  }
  Socket* raw = nullptr;
  std::string reason;
  const Status relayed = DialRelayWithRefresh(relay, refresh, policy, &raw, &reason);
  if (!IsOk(relayed) || raw == nullptr) {
    return IsOk(relayed) ? Status::IoError : relayed;
  }
  const char* const target_name = endpoint.host[0] != '\0' ? endpoint.host : "nycdesk-relay";
  return DialSessionOver(std::unique_ptr<Socket>(raw), tls, target_name, "relay", timeout_ms, out,
                         info);
}

Status DialSessionOrRelay(const Endpoint& endpoint, const RelayEndpoint& relay, const SessionTlsConfig& tls,
                         std::uint32_t timeout_ms, Socket** out, SessionTlsInfo* info) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (!relay.configured()) {
    return DialSession(endpoint, tls, timeout_ms, out, info);
  }
  Socket* raw = nullptr;
  std::string reason;
  const Status relayed = DialRelay(relay, &raw, &reason);
  if (!IsOk(relayed) || raw == nullptr) {
    return IsOk(relayed) ? Status::IoError : relayed;
  }
  // SNI 用宿主登记的地址名；中继路径下 pin 才是身份判据，SNI 只影响握手报文的内容。
  const char* const target_name = endpoint.host[0] != '\0' ? endpoint.host : "nycdesk-relay";
  return DialSessionOver(std::unique_ptr<Socket>(raw), tls, target_name, "relay", timeout_ms, out,
                         info);
}

}  // namespace transport
}  // namespace nycdesk
