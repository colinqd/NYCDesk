// 自动解锁触发策略（纯逻辑，无平台头）。

#include "nycdesk/session/auto_unlock.hpp"

namespace nycdesk {
namespace session {

AutoUnlockDecision AutoUnlockPolicy::OnLocked(const AutoUnlockState& state) {
  // 抑制位只对「下一次锁屏」有效，无论这一轮最后试不试都要消费掉。
  const bool suppressed = suppress_next_;
  suppress_next_ = false;
  if (suppressed) {
    // 这一轮由主控端的「锁屏」按钮造成：标记为「已处理」，免得同一个锁屏事件
    // 后面重复上报时又走一遍（那样会在用户手动解锁之后莫名解锁）。
    tried_this_episode_ = true;
    return AutoUnlockDecision{false, "remote_lock"};
  }
  if (!state.enabled) {
    return AutoUnlockDecision{false, "disabled"};
  }
  if (!state.learned) {
    // 凭据不存在（从未学过 / 用户刚点了「清除已学密码」）：连续失败计数属于**一份凭据**，
    // 凭据不在了就没有预算可谈。这里不归零的话，用户清掉旧口令、重新学会新口令之后，
    // 上一份口令的失败数会让他下一次锁屏起永远停手 —— 而界面还写着「已学习」。
    ResetFailures();
    return AutoUnlockDecision{false, "not_learned"};
  }
  if (!state.available) {
    // 服务没跑/没有交互会话：不是口令问题，也不该消耗尝试预算。
    return AutoUnlockDecision{false, "service_unavailable"};
  }
  if (tried_this_episode_) {
    return AutoUnlockDecision{false, "already_tried"};
  }
  if (consecutive_failures() >= failure_limit_) {
    // 连续失败用满：存的口令不许被反复喂给账户锁定策略。**成功会清零**，所以
    // 「每天都解锁成功」的用户永远不会撞到这个上限 —— 只有口令真过期/环境真坏才停手。
    // 计数不随会话重连、开关切换或凭据变更清零：否则反复重连就等于无限试口令。
    return AutoUnlockDecision{false, "failure_limit"};
  }
  tried_this_episode_ = true;
  return AutoUnlockDecision{true, "ok"};
}

void AutoUnlockPolicy::OnAttemptResult(AutoUnlockAttemptResult result) noexcept {
  if (result == AutoUnlockAttemptResult::Skipped) {
    // 闸门忙 = 这次根本没执行（口令没被送出去）。记成失败会让「手动正在解锁」
    // 吃掉一次自动尝试机会，而那一轮本来就该跳过。
    return;
  }
  const int next = result == AutoUnlockAttemptResult::Unlocked ? 0 : consecutive_failures() + 1;
  if (failures_ != nullptr) {
    failures_->store(next);
  } else {
    local_failures_.store(next);
  }
}

}  // namespace session
}  // namespace nycdesk
