// 一次会话建立的**单一预算**：打洞 → SRP 配对 → 会话 TLS → 对端首字节。
//
// 为什么必须只有一个（NYCD-250）：四个窗口原先各自写死（打洞 3s / SRP 10s / 握手 5s /
// 宿主等首字节 4s）。慢机器上打洞先吃掉自己的那份，后面的阶段照旧按写死的窗口到期，
// 于是「错 pin」被洗成「握手超时」、`session_link=udp` 永远等不到 —— CI 的 2 核 runner 上
// 打洞实测 9.2s，就是这个形状（原文见 reports/NYCD-250.md）。窗口之间没有关系可言，
// 所以调大任何一个都只是把红点挪到下一个阶段。
//
// 派生关系（本文件的契约；要改就只改 [FromMs] 这一处）：
//   punch_ms      = 总预算 / 3   本端打洞自己的探测窗口
//   auth_ms       = 总预算 / 3   SRP-6a 自己的一次往返窗口（与握手同源）
//   handshake_ms  = 总预算 / 3   一次会话 TLS 握手的**自身工作量**（宿主 accept 侧）
//   first_byte_ms = punch_ms + handshake_ms
//                 等一个**可能还在打洞**的对端：宿主等它的第一个字节、主控端在打洞腿上
//                 等第一个 TLS 记录，都是这一份。它必须 >= punch + handshake —— 这条
//                 关系就是 CI 反复红的那条（COL-257 / NYCD-250），由 session_budget_test 钉住。
//
// 为什么 first_byte 不是另一个三分之一：对端可以在打洞上花满它整份 punch_ms，之后才轮到
// 握手。把这段时间算进"本端握手预算"里，才不会有「本端宣布打通、对端还在打」的假超时。
//
// 跨进程注意：两端各自从自己的预算推出四个窗口，所以**两端的预算必须同量级**。壳给的
// 默认值（[Default]）是对齐的；测试里两端必须用**同一个** SessionBudget 构造器。

#ifndef NYCDESK_SESSION_SESSION_BUDGET_HPP_
#define NYCDESK_SESSION_SESSION_BUDGET_HPP_

#include <cstdint>

namespace nycdesk {
namespace session {

// 产品默认的一次会话建立总预算。改它等于同时改四个窗口（这正是本文件存在的理由）。
inline constexpr std::uint32_t kDefaultSessionTotalMs = 15000;

// 零窗口在若干层里是"永不超时"的意思（Channel::Tick、AcceptSession 的 0 分支），
// 所以任何一环都不许被算成 0：总量给得再小也至少留 1ms，让"配置错"表现为超时而不是挂死。
constexpr std::uint32_t SessionStageMs(std::uint32_t value) noexcept {
  return value == 0 ? 1u : value;
}

constexpr std::uint32_t SessionStageSumMs(std::uint32_t a, std::uint32_t b) noexcept {
  const std::uint64_t sum = static_cast<std::uint64_t>(a) + static_cast<std::uint64_t>(b);
  return sum > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(sum);
}

struct SessionBudget {
  std::uint32_t total_ms{0};
  std::uint32_t punch_ms{0};
  std::uint32_t auth_ms{0};
  std::uint32_t handshake_ms{0};
  std::uint32_t first_byte_ms{0};

  // 总预算 → 四个窗口。0 = 用产品默认（零初始化的配置仍然能用，不需要每处都填）。
  static constexpr SessionBudget FromMs(std::uint32_t total_ms) noexcept {
    SessionBudget budget;
    budget.total_ms = total_ms == 0 ? kDefaultSessionTotalMs : total_ms;
    const std::uint32_t stage = SessionStageMs(budget.total_ms / 3);
    budget.punch_ms = stage;
    budget.auth_ms = stage;
    budget.handshake_ms = stage;
    budget.first_byte_ms = SessionStageSumMs(budget.punch_ms, budget.handshake_ms);
    return budget;
  }

  static constexpr SessionBudget Default() noexcept {
    return FromMs(kDefaultSessionTotalMs);
  }
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_SESSION_BUDGET_HPP_
