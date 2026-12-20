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
//   4. **连续失败**最多 kDefaultFailureLimit 次，成功一次就清零。
//
// 第 4 条为什么是「连续失败」而不是「总次数」：口令他可能是对的。按总次数算的代价是
// 「一天锁屏 3 次（每次都解锁成功）之后，第 4 次起静默不再自动解锁，而设置页还写着已学习」，
// 用户会以为功能坏了 —— 这类「用久了就失效」的上限比没有上限更难查。只有连续失败
// （口令不对 / 环境异常）才说明存的口令确实不能用，那时停手才有意义。
//
// 预算为什么挂在**进程**上而不是会话上：宿主被壳反复拉起/重连会重进 RunHost，
// 若计数跟着会话清零，远端只要断线重连就能无限试口令，把账户锁定阈值撞穿。所以计数由
// 调用方传进来（进程级变量）；拿不到外部计数时才退化成实例内计数（单测）。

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

// 一次自动尝试实际发生了什么。**必须区分「跳过了」**：闸门忙时那次根本没执行，
// 把它记成失败会让「手动正在解锁」白吃掉一次尝试机会。
enum class AutoUnlockAttemptResult {
  Unlocked,
  Failed,
  Skipped,
};

class AutoUnlockPolicy {
 public:
  static constexpr int kDefaultFailureLimit = 3;

  // process_failures 非空时用它当**进程级**连续失败计数（宿主在同一个进程里重进 RunHost
  // 也必须接着用）；为空则用实例内计数（单测 / 一次性进程）。
  explicit AutoUnlockPolicy(int failure_limit = kDefaultFailureLimit,
                            std::atomic<int>* process_failures = nullptr)
      : failure_limit_(failure_limit < 1 ? 1 : failure_limit), failures_(process_failures) {}

  // 锁屏事件（或「会话建立时已经锁着」）调用一次。
  AutoUnlockDecision OnLocked(const AutoUnlockState& state);

  // 一次尝试的结论：成功清零，失败 +1，跳过不动 —— 只有连续失败才停手。
  void OnAttemptResult(AutoUnlockAttemptResult result) noexcept;

  // 观察到解锁：下一次锁屏可以再试。
  void OnUnlocked() noexcept { tried_this_episode_ = false; }

  // 手动解锁成功之后**新凭据已经落盘**：预算从零开始。与 OnUnlocked 分开：解锁成功
  // 证明的是「用户刚输入的口令对」，而存下来的那份旧口令可能仍然是错的 —— 拿它清零预算，
  // 用户每锁一次屏就白撞一次账户锁定策略（连续 10 次就把账户锁了）。只有真的换了凭据
  // 才配拿回预算。
  void OnLearned() noexcept { ResetFailures(); }

  int failure_limit() const noexcept { return failure_limit_; }

  // 主控端请求「锁屏」成功后调用：那一轮锁屏不许被自动解锁立刻撤销。
  void SuppressNextLock() noexcept { suppress_next_ = true; }

  int consecutive_failures() const noexcept {
    return failures_ != nullptr ? failures_->load() : local_failures_.load();
  }

 private:
  void ResetFailures() noexcept {
    if (failures_ != nullptr) {
      failures_->store(0);
    } else {
      local_failures_.store(0);
    }
  }

  int failure_limit_;
  std::atomic<int>* failures_{nullptr};
  std::atomic<int> local_failures_{0};
  bool tried_this_episode_{false};
  bool suppress_next_{false};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_AUTO_UNLOCK_HPP_
