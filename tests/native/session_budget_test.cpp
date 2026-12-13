// 会话建立单一预算的契约单测：四个窗口必须从**一个**总预算派生，而且关系不许被改回去。
//
// 为什么这条要单测：这四个数原先各自写死，于是慢机器上「打洞吃掉大半预算 → 后面的阶段
// 必然超时」，而超时会把身份类失败洗掉（错 pin 表现为"握手超时"）。CI 反复红就是这个形状
// （reports/NYCD-250.md）。派生公式一旦被谁改回"各自一个常数"，在快机器上**没有任何用例
// 会红** —— 所以关系本身必须在这里被钉住：first_byte >= punch + handshake，且四者同源。
#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/session/session_budget.hpp"

namespace {

using nycdesk::session::kDefaultSessionTotalMs;
using nycdesk::session::SessionBudget;

constexpr std::uint32_t kTotals[] = {9000, 12000, 15000, 20000, 30000, 60000};

}  // namespace

// 默认：一条会话的总预算是一个数，四个窗口是它的三等分 + 它们的和。
TEST(session_budget_default_is_one_number) {
  const SessionBudget budget = SessionBudget::Default();
  CHECK_EQ(budget.total_ms, kDefaultSessionTotalMs);
  CHECK_EQ(budget.punch_ms, kDefaultSessionTotalMs / 3);
  CHECK_EQ(budget.auth_ms, kDefaultSessionTotalMs / 3);
  CHECK_EQ(budget.handshake_ms, kDefaultSessionTotalMs / 3);
  CHECK_EQ(budget.first_byte_ms, kDefaultSessionTotalMs / 3 * 2);
  CHECK(SessionBudget::FromMs(0).total_ms == SessionBudget::Default().total_ms);
}

// 契约：等对端首字节的窗口必须覆盖「对端打满它的打洞预算」+「一次握手」。
// 这条是 CI 红过的那个面（COL-257 / NYCD-250）：旧口径是 punch + 1000，握手的量级不在里面。
TEST(session_budget_first_byte_covers_peer_punch_and_handshake) {
  for (const std::uint32_t total : kTotals) {
    const SessionBudget budget = SessionBudget::FromMs(total);
    CHECK_EQ(budget.total_ms, total);
    CHECK(budget.first_byte_ms >= budget.punch_ms + budget.handshake_ms);
    // auth 与 handshake 同源：两处各写一个数，就又回到"改了一个忘了另一个"的老路。
    CHECK_EQ(budget.auth_ms, budget.handshake_ms);
    // 四者都不许超过总预算（否则"总预算"这个名字就是假的）。
    CHECK(budget.first_byte_ms <= budget.total_ms);
    CHECK(budget.punch_ms <= budget.total_ms);
  }
}

// 总预算变大时四个窗口必须**一起**变宽（"任何一环变慢时其余窗口同步变宽"的可测形式）。
TEST(session_budget_windows_grow_together) {
  SessionBudget previous = SessionBudget::FromMs(kTotals[0]);
  for (std::size_t index = 1; index < sizeof(kTotals) / sizeof(kTotals[0]); ++index) {
    const SessionBudget current = SessionBudget::FromMs(kTotals[index]);
    CHECK(current.punch_ms >= previous.punch_ms);
    CHECK(current.auth_ms >= previous.auth_ms);
    CHECK(current.handshake_ms >= previous.handshake_ms);
    CHECK(current.first_byte_ms >= previous.first_byte_ms);
    previous = current;
  }
}

// 零窗口是"永不超时"的意思（Channel::Tick / AcceptSession 的 0 分支），所以再小的总预算
// 也不许算出一个 0 —— 配置错必须表现为超时，不能表现为挂死。
TEST(session_budget_never_derives_zero) {
  for (const std::uint32_t total : {1u, 2u, 3u, 4u, 5u}) {
    const SessionBudget budget = SessionBudget::FromMs(total);
    CHECK(budget.punch_ms >= 1u);
    CHECK(budget.auth_ms >= 1u);
    CHECK(budget.handshake_ms >= 1u);
    CHECK(budget.first_byte_ms >= 1u);
  }
}

// 饱和：总预算给到 uint32 上限时，first_byte（= 2/3）不许回绕成小数。
TEST(session_budget_saturates_instead_of_wrapping) {
  const SessionBudget budget = SessionBudget::FromMs(0xFFFFFFFFu);
  CHECK(budget.total_ms == 0xFFFFFFFFu);
  CHECK(budget.first_byte_ms >= budget.punch_ms);
  CHECK(budget.first_byte_ms >= budget.handshake_ms);
}
