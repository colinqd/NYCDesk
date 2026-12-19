// 自动解锁（功能 2）的**触发策略**：什么时候该拿存下来的口令去试一次。
//
// 为什么策略要单独一层：真正的动作会往登录界面注入口令，试错一次就是 Windows 账户
// 锁定策略上的一次计数。策略错在这里不会让任何用例变红，只会让用户某天发现账户被锁。
// 所以本文件只做判断，不碰锁态、不碰线程、不碰 DPAPI —— 平台层报事实，这里定规矩。
//
// 四条规矩（都有用例）：
//   1. 关着 / 没学到 / 服务不可用 → 一次都不试；
//   2. 同一次锁屏只试一次（不论成败）；解锁后重新武装；
//   3. 主控端刚点过「锁屏」（功能 3）的那一轮不自动解锁 —— 否则两个功能互相撤销；
//   4. 同一进程最多试 kDefaultAttemptLimit 次；凭据变更（重新学习/开关切换）后重新计数。

#ifndef NYCDESK_SESSION_AUTO_UNLOCK_HPP_
#define NYCDESK_SESSION_AUTO_UNLOCK_HPP_

#include <cstdint>

namespace nycdesk {
namespace session {

// 平台层实查到的自动解锁事实（来自凭据文件 + SCM），不是缓存。
struct AutoUnlockState {
  bool enabled{false};
  bool learned{false};
  // 助手服务在跑且有交互会话（= 此刻真能执行一次解锁）。
  bool available{false};
  // 凭据文件的修订号（内容变化即变）。用途只有一个：让「重新学习/重新开启」重置尝试预算。
  std::uint64_t revision{0};
};

struct AutoUnlockDecision {
  bool attempt{false};
  // 不尝试的原因（日志用；attempt=true 时固定为 "ok"）。
  const char* reason{"none"};
};

class AutoUnlockPolicy {
 public:
  static constexpr int kDefaultAttemptLimit = 3;

  explicit AutoUnlockPolicy(int attempt_limit = kDefaultAttemptLimit)
      : attempt_limit_(attempt_limit < 1 ? 1 : attempt_limit) {}

  // 锁屏事件（或「会话建立时已经锁着」）调用一次。
  AutoUnlockDecision OnLocked(const AutoUnlockState& state);

  // 观察到解锁：下一次锁屏可以再试。
  void OnUnlocked() noexcept { tried_this_episode_ = false; }

  // 主控端请求「锁屏」成功后调用：那一轮锁屏不许被自动解锁立刻撤销。
  void SuppressNextLock() noexcept { suppress_next_ = true; }

  int attempts() const noexcept { return attempts_; }

 private:
  int attempt_limit_;
  int attempts_{0};
  bool tried_this_episode_{false};
  bool suppress_next_{false};
  std::uint64_t revision_{0};
  bool revision_known_{false};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_AUTO_UNLOCK_HPP_
