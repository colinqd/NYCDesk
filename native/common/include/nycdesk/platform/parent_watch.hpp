// 宿主的**生命周期归属**：谁起的它，它就该跟着谁死。
//
// 为什么需要这一层：桌面壳用 `Process.start` 起 `nycdesk_host.exe`，而 Windows 上父子
// 进程之间没有任何自动的生存期关系 —— 壳退出（正常关闭、崩溃、被强杀）之后子进程照样活着。
// 那个孤儿持有生产档位的单实例锁，用户再打开桌面端只能看到"本机已有另一个被控端在运行"，
// 而那个"另一个"没有窗口、没有托盘、也没有任何入口能停它（2026-12-02 现场：PID 7856）。
//
// 为什么是"父进程消失 → 走正常收工路径"而不是 Job 对象：Job 的 KILL_ON_JOB_CLOSE 是
// 强杀，宿主来不及放锁、来不及删实例记录、来不及停采集。下一任宿主只能靠 `lock=adopted`
// 去捡一把无主锁，而用户看到的现象仍然是"有一个宿主占着身份"。这条通道要的是**收工**，
// 不是"死掉"。
//
// 分工（与 host_instance.hpp 同一口径）：
//   * 本文件：契约 + "一个对象只观察一个父进程、回调归谁、怎么收工"（平台无关，写一遍）；
//   * win_media / linux_media：只有 [WaitForParentExit] —— 怎么知道父进程没了；
//   * 宿主壳（native/host/main.cpp）：父进程没了之后做什么（置 stop_requested）。
//     "做什么"不进平台层，因为它是业务决定，不是 OS 能力。

#ifndef NYCDESK_PLATFORM_PARENT_WATCH_HPP_
#define NYCDESK_PLATFORM_PARENT_WATCH_HPP_

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>
#include <utility>

namespace nycdesk {
namespace platform {

// 阻塞到父进程结束，或者 `stop` 被置位。
//
// 返回 true  = 父进程确实结束了（调用方该收工）。开始时就不存在也算。
// 返回 false = 被叫停（`stop` 置位），或者拿不到父进程句柄这种环境问题。
//
// 两个平台都必须做到"PID 复用不算父进程还活着"：Windows 等的是**进程句柄**，
// Linux 核对 `/proc/<pid>` 的创建时刻。这条是承重的 —— 父进程退出后 PID 会被复用，
// 只看"这个 pid 还在"会让宿主永远收不了工。
bool WaitForParentExit(int parent_pid, const std::atomic<bool>& stop);

// 观察一个进程（通常是桌面壳）的存活。它一消失，回调就被调用一次。
//
// 回调**跑在后台线程**上：调用方自己要保证被回调碰到的东西是线程安全的
// （宿主壳里是一个 std::atomic<bool> 和一行 stdout）。回调里不要调用 Stop()：那会 join
// 自己。
class ParentProcessWatch {
 public:
  ParentProcessWatch() = default;
  ~ParentProcessWatch() { Stop(); }

  ParentProcessWatch(const ParentProcessWatch&) = delete;
  ParentProcessWatch& operator=(const ParentProcessWatch&) = delete;

  // 开始观察。返回 false 只代表"这次没绑上"（参数不对、对象已在观察、拿不到父进程句柄），
  // 调用方据此降级并留证据，**不要**因此拒绝启动：绑不上是少一层保护，不是被控不能用。
  //
  // 父进程在开始时就已经不存在时，回调会在后台线程上立刻被调用一次 —— 宿主本来就没有主人，
  // 早一点收工比晚一点好。
  bool Start(int parent_pid, std::function<void()> on_gone) {
    if (started_ || parent_pid <= 0 || !on_gone) {
      return false;
    }
    started_ = true;
    on_gone_ = std::move(on_gone);
    thread_ = std::thread([this, parent_pid]() {
      if (!WaitForParentExit(parent_pid, stop_) || stop_.load()) {
        return;
      }
      const std::function<void()>& callback = on_gone_;
      if (callback) {
        callback();
      }
    });
    return true;
  }

  // 停止观察并等后台线程退出（幂等）。宿主正常收工前调它，避免线程在 main 的栈帧没了
  // 之后还去碰调用方的回调对象。
  void Stop() {
    if (!started_) {
      return;
    }
    started_ = false;
    stop_.store(true);
    if (thread_.joinable()) {
      thread_.join();
    }
    on_gone_ = nullptr;
  }

 private:
  bool started_{false};
  std::atomic<bool> stop_{false};
  std::thread thread_;
  std::function<void()> on_gone_;
};

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_PLATFORM_PARENT_WATCH_HPP_
