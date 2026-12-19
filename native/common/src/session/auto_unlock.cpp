// 自动解锁触发策略（纯逻辑，无平台头）。

#include "nycdesk/session/auto_unlock.hpp"

namespace nycdesk {
namespace session {

AutoUnlockDecision AutoUnlockPolicy::OnLocked(const AutoUnlockState& state) {
  // 凭据变了（重新学习、开关切换、文件被另一个进程改过）＝ 换了一份设置，重新计数。
  // 放在最前面：否则「用户改了设置」会被上一次的尝试预算挡住，而界面上看不出来。
  if (!revision_known_ || state.revision != revision_) {
    revision_ = state.revision;
    revision_known_ = true;
    attempts_ = 0;
    tried_this_episode_ = false;
  }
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
  if (attempts_ >= attempt_limit_) {
    // 存错的口令不许被反复喂给账户锁定策略：用满预算就停手，直到用户改设置。
    return AutoUnlockDecision{false, "attempt_limit"};
  }
  tried_this_episode_ = true;
  ++attempts_;
  return AutoUnlockDecision{true, "ok"};
}

}  // namespace session
}  // namespace nycdesk
