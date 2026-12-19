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
    return AutoUnlockDecision{false, "not_learned"};
  }
  if (!state.available) {
    // 服务没跑/没有交互会话：不是口令问题，也不该消耗一次尝试预算。
    return AutoUnlockDecision{false, "service_unavailable"};
  }
  if (tried_this_episode_) {
    return AutoUnlockDecision{false, "already_tried"};
  }
  const int used = attempts();
  if (used >= attempt_limit_) {
    // 存错的口令不许被反复喂给账户锁定策略：用满预算就停手。
    // **预算不随会话/凭据变更清零**：只有宿主进程重启才会重置 —— 否则反复重连
    // 就等于无限试口令（这是安全缺陷，不是体验问题）。
    return AutoUnlockDecision{false, "attempt_limit"};
  }
  tried_this_episode_ = true;
  if (budget_ != nullptr) {
    budget_->store(used + 1);
  } else {
    local_budget_.store(used + 1);
  }
  return AutoUnlockDecision{true, "ok"};
}

}  // namespace session
}  // namespace nycdesk
