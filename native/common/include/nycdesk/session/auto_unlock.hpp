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
//   4. **进程生命周期内**最多试 kDefaultAttemptLimit 次。
//
// 第 4 条为什么是「进程」而不是「一场会话」：宿主被壳反复拉起/重连会重进 RunHost，
// 若预算跟着会话清零，远端只要断线重连就能无限试口令，把账户锁定阈值撞穿。所以预算
// 由调用方传进来（进程级变量）；这里只在拿不到外部预算时才退化成实例内计数（单测）。

#ifndef NYCDESK_SESSION_AUTO_UNLOCK_HPP_
#define NYCDESK_SESSION_AUTO_UNLOCK_HPP_

#include <atomic>
#include <cstdint>

namespace nycdesk {
namespace session {

// 平台层实查到的自动解锁事实（来自凭据文件 + SCM），不是缓存。
struct AutoUnlockState {
  bool enabled{false};
  bool learned{false};
  // 助手服务在跑且有交互会话（= 此刻真能执行一次解锁）。
  bool available{false};
};

struct AutoUnlockDecision {
  bool attempt{false};
  // 不尝试的原因（日志用；attempt=true 时固定为 "ok"）。
  const char* reason{"none"};
};

class AutoUnlockPolicy {
 public:
  static constexpr int kDefaultAttemptLimit = 3;

  // process_attempts 非空时用它当**进程级**预算（宿主在同一个进程里重进 RunHost
  // 也必须继续扣）；为空则用实例内计数（单测 / 一次性进程）。
  explicit AutoUnlockPolicy(int attempt_limit = kDefaultAttemptLimit,
                            std::atomic<int>* process_attempts = nullptr)
      : attempt_limit_(attempt_limit < 1 ? 1 : attempt_limit),
        budget_(process_attempts) {}

  // 锁屏事件（或「会话建立时已经锁着」）调用一次。
  AutoUnlockDecision OnLocked(const AutoUnlockState& state);

  // 观察到解锁：下一次锁屏可以再试。
  void OnUnlocked() noexcept { tried_this_episode_ = false; }

  // 主控端请求「锁屏」成功后调用：那一轮锁屏不许被自动解锁立刻撤销。
  void SuppressNextLock() noexcept { suppress_next_ = true; }

  int attempts() const noexcept { return budget_ != nullptr ? budget_->load() : local_budget_.load(); }

 private:
  int attempt_limit_;
  std::atomic<int>* budget_{nullptr};
  std::atomic<int> local_budget_{0};
  bool tried_this_episode_{false};
  bool suppress_next_{false};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_AUTO_UNLOCK_HPP_
