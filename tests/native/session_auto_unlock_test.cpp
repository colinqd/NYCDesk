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
#include "nycdesk/session/session_control.hpp"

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

// 结论 → 预算口径（host_runner 的接线现在只调这一个纯函数）。
//
// 为什么必须钉：NotLocked 表示「会话已经不锁了、口令一次都没注入」（用户常常先一步手动
// 解锁），Busy 表示「闸门忙、这次没执行」。两者按失败计数，用户看到的是「自动解锁用一阵
// 就莫名其妙不灵了」—— 预算被没发生的事吃掉了。八个结论逐个表态：新增一个结论会先让
// -Wswitch 在编译期报错（构建是 WERROR），这里再逐个补断言。
TEST(session_auto_unlock_result_mapping_skips_attempts_that_never_ran) {
  using nycdesk::session::AutoUnlockAttemptFor;
  using nycdesk::session::UnlockResult;

  CHECK(AutoUnlockAttemptFor(UnlockResult::Unlocked) == AutoUnlockAttemptResult::Unlocked);
  CHECK(AutoUnlockAttemptFor(UnlockResult::WrongPassword) == AutoUnlockAttemptResult::Failed);
  CHECK(AutoUnlockAttemptFor(UnlockResult::NotLocked) == AutoUnlockAttemptResult::Skipped);
  CHECK(AutoUnlockAttemptFor(UnlockResult::Busy) == AutoUnlockAttemptResult::Skipped);
  // 执行端本身不具备条件：仍算失败，停手才是要的信号。
  CHECK(AutoUnlockAttemptFor(UnlockResult::Unavailable) == AutoUnlockAttemptResult::Failed);
  CHECK(AutoUnlockAttemptFor(UnlockResult::Disabled) == AutoUnlockAttemptResult::Failed);
  CHECK(AutoUnlockAttemptFor(UnlockResult::Failed) == AutoUnlockAttemptResult::Failed);
  CHECK(AutoUnlockAttemptFor(UnlockResult::NotSupported) == AutoUnlockAttemptResult::Failed);
}

// 与预算的接线效果（宿主拿到的正是 OnAttemptResult 这一下）：NotLocked 走满 5 轮也不许
// 吃掉一次预算；同一形状换成真的失败，预算必须用满 —— 否则上面那个 0 也可能只是「什么都没记」。
TEST(session_auto_unlock_forgotten_credential_gives_a_fresh_budget) {
  // 用户点了「清除已学密码」（learned 变 false）：连续失败属于**一份凭据**，
  // 凭据不在了就没有预算可谈。不归零的话，重新学会新口令之后下一次锁屏仍会静默停手。
  AutoUnlockPolicy policy;
  for (int round = 0; round < 3; ++round) {
    OneRound(&policy, AutoUnlockAttemptResult::Failed);
  }
  CHECK_EQ(policy.consecutive_failures(), 3);
  CHECK(!Attempts(policy.OnLocked(Ready())));

  AutoUnlockState no_credential = Ready(/*enabled=*/true, /*learned=*/false);
  CHECK(!Attempts(policy.OnLocked(no_credential)));
  CHECK_EQ(policy.consecutive_failures(), 0);

  // 重新学到之后从零开始：第一次失败不该立刻又停手。
  CHECK(Attempts(policy.OnLocked(Ready())));
  policy.OnAttemptResult(AutoUnlockAttemptResult::Failed);
  CHECK_EQ(policy.consecutive_failures(), 1);
}

TEST(session_auto_unlock_learning_a_new_credential_clears_the_streak) {
  // 手动解锁成功 + 新凭据落盘（宿主调 OnLearned）：预算从零开始。
  // 与 OnUnlocked 分开的理由：手动解锁证明的是「用户刚输入的口令对」，
  // 存下来的旧口令可能仍然是错的 —— 拿它清零预算，每锁一次屏就白撞一次账户锁定。
  AutoUnlockPolicy policy;
  for (int round = 0; round < 3; ++round) {
    OneRound(&policy, AutoUnlockAttemptResult::Failed);
  }
  CHECK_EQ(policy.consecutive_failures(), 3);
  CHECK(!Attempts(policy.OnLocked(Ready())));

  policy.OnLearned();
  CHECK_EQ(policy.consecutive_failures(), 0);
  CHECK(Attempts(policy.OnLocked(Ready())));
}

TEST(session_auto_unlock_limit_is_reported_for_the_ui_marker) {
  // 宿主用 failure_limit() 判「该给设置页留 stale 标记了」：它与停手的判据必须是同一个数。
  AutoUnlockPolicy policy;
  for (int round = 0; round < policy.failure_limit(); ++round) {
    OneRound(&policy, AutoUnlockAttemptResult::Failed);
  }
  CHECK_EQ(policy.consecutive_failures(), policy.failure_limit());
  CHECK(!Attempts(policy.OnLocked(Ready())));
}

TEST(session_auto_unlock_not_locked_does_not_consume_budget) {
  using nycdesk::session::AutoUnlockAttemptFor;
  using nycdesk::session::UnlockResult;

  AutoUnlockPolicy never_locked;
  for (int round = 0; round < 5; ++round) {
    CHECK(Attempts(never_locked.OnLocked(Ready())));
    never_locked.OnAttemptResult(AutoUnlockAttemptFor(UnlockResult::NotLocked));
    never_locked.OnUnlocked();
  }
  CHECK_EQ(never_locked.consecutive_failures(), 0);
  CHECK(Attempts(never_locked.OnLocked(Ready())));

  AutoUnlockPolicy failing;
  for (int round = 0; round < AutoUnlockPolicy::kDefaultFailureLimit; ++round) {
    CHECK(Attempts(failing.OnLocked(Ready())));
    failing.OnAttemptResult(AutoUnlockAttemptFor(UnlockResult::WrongPassword));
    failing.OnUnlocked();
  }
  CHECK_EQ(failing.consecutive_failures(), AutoUnlockPolicy::kDefaultFailureLimit);
  CHECK(!Attempts(failing.OnLocked(Ready())));
}

// 自动解锁的瞬时不可用重试：只重试 Unavailable，且有界。
//
// 红证（2026-12-23 17:19:12）：锁屏瞬间助手撞上安全桌面切换（SendInput win32=5 → 退出码 4
// → Unavailable），宿主一次失败就放弃，机器停在锁屏。重试必须只认 Unavailable：
// WrongPassword 重试会撞账户锁定策略；Failed 包含「结果未知（链路中断，口令可能已经
// 打进去了）」，重试可能重复注入；Busy/NotLocked 是跳过，不该重试。
TEST(session_auto_unlock_retries_only_unavailable_and_bounded) {
  using nycdesk::session::ShouldRetryAutoUnlock;
  using nycdesk::session::UnlockResult;

  CHECK(ShouldRetryAutoUnlock(UnlockResult::Unavailable, 1));
  CHECK(ShouldRetryAutoUnlock(UnlockResult::Unavailable, 2));
  // 用满 kAutoUnlockMaxAttempts 次之后不再重试（有界）。
  CHECK(!ShouldRetryAutoUnlock(UnlockResult::Unavailable, 3));
  CHECK(!ShouldRetryAutoUnlock(UnlockResult::Unavailable, 4));
  CHECK(!ShouldRetryAutoUnlock(UnlockResult::Unavailable, 0));
  CHECK(!ShouldRetryAutoUnlock(UnlockResult::Unavailable, -1));

  // 其它结论一律不重试：成功/跳过不需要，WrongPassword/Failed 重试有安全代价。
  CHECK(!ShouldRetryAutoUnlock(UnlockResult::Unlocked, 1));
  CHECK(!ShouldRetryAutoUnlock(UnlockResult::WrongPassword, 1));
  CHECK(!ShouldRetryAutoUnlock(UnlockResult::NotLocked, 1));
  CHECK(!ShouldRetryAutoUnlock(UnlockResult::Disabled, 1));
  CHECK(!ShouldRetryAutoUnlock(UnlockResult::Failed, 1));
  CHECK(!ShouldRetryAutoUnlock(UnlockResult::NotSupported, 1));
  CHECK(!ShouldRetryAutoUnlock(UnlockResult::Busy, 1));

  static_assert(nycdesk::session::kAutoUnlockMaxAttempts == 3, "重试次数必须是有界的 3 次");
  static_assert(nycdesk::session::kAutoUnlockRetryDelayMs >= 100 &&
                    nycdesk::session::kAutoUnlockRetryDelayMs <= 1000,
                "重试间隔必须是几百毫秒量级");
}
