// 自动解锁（功能 2）的触发策略：用假凭据把「什么时候该试一次」钉住。
//
// 为什么这一层必须单独测：真正的自动解锁会往登录界面注入口令，失败一次就是 Windows
// 账户锁定策略上的一次计数。策略错了不会让任何用例变红，只会让用户某天发现账户被锁。
// 所以要钉住的是五条边界：
//   1. 关着 / 没学到 / 服务不可用 → 一次都不试；
//   2. 同一次锁屏只试一次（不论成功失败），解锁后才重新武装；
//   3. 主控端点过「锁屏」之后的那一轮锁屏不自动解锁（否则功能 3 会被自己立刻撤销）；
//   4. **连续失败** 3 次才停手，成功一次清零 —— 按总次数算会让「每天解锁成功」的用户
//      在第 4 次锁屏之后静默失效；
//   5. 闸门忙（Skipped）不计数，连续失败计数跨 RunHost 延续（重连不许刷新）。

#include <atomic>
#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/session/auto_unlock.hpp"

namespace {

using namespace nycdesk;
using nycdesk::session::AutoUnlockAttemptResult;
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

// 一轮「锁屏 → 尝试 → 结论 → 解锁」：尽量贴近宿主真实的调用顺序。
void OneRound(AutoUnlockPolicy* policy, AutoUnlockAttemptResult result) {
  CHECK(Attempts(policy->OnLocked(Ready())));
  policy->OnAttemptResult(result);
  policy->OnUnlocked();
}

}  // namespace

TEST(session_auto_unlock_disabled_or_unlearned_or_unavailable_never_attempts) {
  AutoUnlockPolicy policy;
  CHECK(!Attempts(policy.OnLocked(Ready(/*enabled=*/false))));
  CHECK(!Attempts(policy.OnLocked(Ready(/*enabled=*/true, /*learned=*/false))));
  CHECK(!Attempts(policy.OnLocked(Ready(/*enabled=*/true, /*learned=*/true,
                                       /*available=*/false))));
  // 一次都没试过：失败计数不该被「预检失败」推高。
  CHECK_EQ(policy.consecutive_failures(), 0);
}

TEST(session_auto_unlock_once_per_lock_episode) {
  AutoUnlockPolicy policy;
  CHECK(Attempts(policy.OnLocked(Ready())));
  // 同一个锁屏事件被重复上报（轮询兜底每 500ms 报一次同值）时不许再试。
  CHECK(!Attempts(policy.OnLocked(Ready())));

  // 解锁之后再次锁屏：新一轮，允许再试一次。
  policy.OnAttemptResult(AutoUnlockAttemptResult::Unlocked);
  policy.OnUnlocked();
  CHECK(Attempts(policy.OnLocked(Ready())));
}

TEST(session_auto_unlock_suppresses_remote_lock_episode) {
  AutoUnlockPolicy policy;
  // 主控端点了「锁屏」：下一轮锁屏由这次请求造成，不能立刻又被自动解锁。
  policy.SuppressNextLock();
  CHECK(!Attempts(policy.OnLocked(Ready())));
  CHECK_EQ(policy.consecutive_failures(), 0);

  // 抑制只针对那一轮：解锁之后用户再锁屏（或远端再连上时锁着）就该恢复。
  policy.OnUnlocked();
  CHECK(Attempts(policy.OnLocked(Ready())));
}

TEST(session_auto_unlock_four_successes_never_hit_the_limit) {
  // 这条钉住的是一个真实后果：按「总次数」算的预算会让「一天锁屏 3 次、每次密码都对」
  // 的用户在第 4 次起静默不再自动解锁，而设置页还写着「已学习」。
  AutoUnlockPolicy policy(AutoUnlockPolicy::kDefaultFailureLimit);
  for (int round = 0; round < 4; ++round) {
    OneRound(&policy, AutoUnlockAttemptResult::Unlocked);
    CHECK_EQ(policy.consecutive_failures(), 0);
  }
}

TEST(session_auto_unlock_stops_after_three_consecutive_failures) {
  AutoUnlockPolicy policy(AutoUnlockPolicy::kDefaultFailureLimit);
  for (int round = 0; round < 3; ++round) {
    OneRound(&policy, AutoUnlockAttemptResult::Failed);
  }
  CHECK_EQ(policy.consecutive_failures(), 3);

  // 第 4 次不再试：存错的口令不许被反复喂给账户锁定策略。
  const AutoUnlockDecision decision = policy.OnLocked(Ready());
  CHECK(!Attempts(decision));
  CHECK_EQ(std::string(decision.reason), std::string("failure_limit"));
}

TEST(session_auto_unlock_success_clears_the_failure_streak) {
  AutoUnlockPolicy policy(AutoUnlockPolicy::kDefaultFailureLimit);
  OneRound(&policy, AutoUnlockAttemptResult::Failed);
  OneRound(&policy, AutoUnlockAttemptResult::Failed);
  CHECK_EQ(policy.consecutive_failures(), 2);

  // 成功一次：连续失败归零，所以「攒了两次失败」不会累加到停手。
  OneRound(&policy, AutoUnlockAttemptResult::Unlocked);
  CHECK_EQ(policy.consecutive_failures(), 0);

  // 归零之后又能试三次：停手的判据是「连续」而不是「累计」。
  for (int round = 0; round < 3; ++round) {
    OneRound(&policy, AutoUnlockAttemptResult::Failed);
  }
  CHECK_EQ(policy.consecutive_failures(), 3);
  CHECK(!Attempts(policy.OnLocked(Ready())));
}

TEST(session_auto_unlock_skipped_attempt_does_not_count) {
  // 闸门忙（手动解锁正在进行）那一次根本没执行：记成失败会让「用户正在输密码」
  // 白吃掉一次自动尝试机会。
  AutoUnlockPolicy policy(AutoUnlockPolicy::kDefaultFailureLimit);
  for (int round = 0; round < 5; ++round) {
    OneRound(&policy, AutoUnlockAttemptResult::Skipped);
    CHECK_EQ(policy.consecutive_failures(), 0);
  }
  CHECK(Attempts(policy.OnLocked(Ready())));
}

TEST(session_auto_unlock_failure_streak_survives_reentering_the_session) {
  // 宿主重进 RunHost（壳重启/断线重连）会新建一个 policy 实例；连续失败计数由进程级
  // 变量带着走，新实例必须接着算 —— 跟着会话清零等于给远端一个「重连就能无限试口令」的入口。
  std::atomic<int> process_failures{0};
  {
    AutoUnlockPolicy first(AutoUnlockPolicy::kDefaultFailureLimit, &process_failures);
    for (int round = 0; round < 3; ++round) {
      OneRound(&first, AutoUnlockAttemptResult::Failed);
    }
    CHECK(!Attempts(first.OnLocked(Ready())));
  }
  AutoUnlockPolicy second(AutoUnlockPolicy::kDefaultFailureLimit, &process_failures);
  CHECK(!Attempts(second.OnLocked(Ready())));
  CHECK_EQ(second.consecutive_failures(), 3);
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
