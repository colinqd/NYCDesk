// 自动解锁（功能 2）的触发策略：用假凭据把「什么时候该试一次」钉住。
//
// 为什么这一层必须单独测：真正的自动解锁会往登录界面注入口令，失败一次就是 Windows
// 账户锁定策略上的一次计数。策略错了不会让任何用例变红，只会让用户某天发现账户被锁。
// 所以要钉住的是四条边界：
//   1. 关着 / 没学到 / 服务不可用 → 一次都不试；
//   2. 同一次锁屏只试一次（不论成功失败），解锁后才重新武装；
//   3. 主控端点过「锁屏」之后的那一轮锁屏不自动解锁（否则功能 3 会被自己立刻撤销）；
//   4. 宿主进程生命周期内最多 3 次，且预算不随会话/凭据变更清零（重连不许刷新预算）。

#include <atomic>
#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/session/auto_unlock.hpp"

namespace {

using namespace nycdesk;
using nycdesk::session::AutoUnlockDecision;
using nycdesk::session::AutoUnlockPolicy;
using nycdesk::session::AutoUnlockState;

AutoUnlockState Ready(bool enabled = true, bool learned = true, bool available = true) {
  AutoUnlockState state;
  state.enabled = enabled;
  state.learned = learned;
  state.available = available;
  return state;
}

bool Attempts(const AutoUnlockDecision& decision) { return decision.attempt; }

}  // namespace

TEST(session_auto_unlock_disabled_or_unlearned_or_unavailable_never_attempts) {
  AutoUnlockPolicy policy;
  CHECK(!Attempts(policy.OnLocked(Ready(/*enabled=*/false))));
  CHECK(!Attempts(policy.OnLocked(Ready(/*enabled=*/true, /*learned=*/false))));
  CHECK(!Attempts(policy.OnLocked(Ready(/*enabled=*/true, /*learned=*/true,
                                       /*available=*/false))));
  // 一次都没试过：attempts 计数不该被「预检失败」推高。
  CHECK_EQ(policy.attempts(), 0);
}

TEST(session_auto_unlock_once_per_lock_episode) {
  AutoUnlockPolicy policy;
  CHECK(Attempts(policy.OnLocked(Ready())));
  // 同一个锁屏事件被重复上报（轮询兜底每 500ms 报一次同值）时不许再试。
  CHECK(!Attempts(policy.OnLocked(Ready())));
  CHECK_EQ(policy.attempts(), 1);

  // 解锁之后再次锁屏：新一轮，允许再试一次。
  policy.OnUnlocked();
  CHECK(Attempts(policy.OnLocked(Ready())));
  CHECK_EQ(policy.attempts(), 2);
}

TEST(session_auto_unlock_suppresses_remote_lock_episode) {
  AutoUnlockPolicy policy;
  // 主控端点了「锁屏」：下一轮锁屏由这次请求造成，不能立刻又被自动解锁。
  policy.SuppressNextLock();
  CHECK(!Attempts(policy.OnLocked(Ready())));
  CHECK_EQ(policy.attempts(), 0);

  // 抑制只针对那一轮：解锁之后用户再锁屏（或远端再连上时锁着）就该恢复。
  policy.OnUnlocked();
  CHECK(Attempts(policy.OnLocked(Ready())));
}

TEST(session_auto_unlock_caps_attempts_per_process) {
  AutoUnlockPolicy policy(3);
  for (int round = 0; round < 3; ++round) {
    CHECK(Attempts(policy.OnLocked(Ready())));
    policy.OnUnlocked();
  }
  // 第 4 次不再试：存错的口令不许被反复喂给账户锁定策略。
  CHECK(!Attempts(policy.OnLocked(Ready())));
  CHECK_EQ(policy.attempts(), 3);
}

TEST(session_auto_unlock_budget_survives_reentering_the_session) {
  // 宿主重进 RunHost（壳重启/断线重连）会新建一个 policy 实例；预算由进程级变量带着走，
  // 新实例必须接着扣 —— 跟着会话清零等于给远端一个「重连就能无限试口令」的入口。
  std::atomic<int> process_attempts{0};
  {
    AutoUnlockPolicy first(AutoUnlockPolicy::kDefaultAttemptLimit, &process_attempts);
    for (int round = 0; round < 3; ++round) {
      CHECK(Attempts(first.OnLocked(Ready())));
      first.OnUnlocked();
    }
    CHECK(!Attempts(first.OnLocked(Ready())));
  }
  AutoUnlockPolicy second(AutoUnlockPolicy::kDefaultAttemptLimit, &process_attempts);
  CHECK(!Attempts(second.OnLocked(Ready())));
  CHECK_EQ(second.attempts(), 3);
}
TEST(session_auto_unlock_decision_carries_a_reason_for_the_log) {
  AutoUnlockPolicy policy;
  const AutoUnlockDecision disabled = policy.OnLocked(Ready(/*enabled=*/false));
  CHECK(!disabled.attempt);
  CHECK(std::string(disabled.reason) != std::string("ok"));

  const AutoUnlockDecision armed = policy.OnLocked(Ready());
  CHECK(armed.attempt);
  CHECK_EQ(std::string(armed.reason), std::string("ok"));
}
