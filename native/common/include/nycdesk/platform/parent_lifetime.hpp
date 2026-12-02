// 生命周期归属的**唯一接线处**：`--parent-pid` → 看门狗 → 停止信号。
//
// 为什么从 `native/host/main.cpp` 里搬出来（2026-12-02，NYCD-93）：
// NYCD-92 把「父进程消失 → 宿主正常收工」写进了那个几千行的 main.cpp，结果是**只有代码路径、
// 没有端到端**——外壳（`ParentProcessWatch`）与会话循环（`host_runner.cpp` 顶部读
// `stop_requested`）都在，但把它们接起来的三行只活在一个没人能起两遍的地方。验收要么照抄一遍
// 那三行（那验的是测试自己写的剧本，NYCD-18：夹具与实现错在同一个假设上，单测永远绿），
// 要么就只能验空闲宿主那一段。
//
// 所以「读哪个原子、谁置位、置位时打哪一行」收在这里一份，宿主壳与跨进程验收走同一个 Arm()。
// 真正的收工动作（放键 → 关通道 → session.done → 放锁 → 删记录）仍各自在会话循环与
// HostInstance 的正常路径上——这里只负责**让它们看见"该走了"**。

#ifndef NYCDESK_PLATFORM_PARENT_LIFETIME_HPP_
#define NYCDESK_PLATFORM_PARENT_LIFETIME_HPP_

#include <atomic>
#include <cstdio>

#include "nycdesk/platform/parent_watch.hpp"

namespace nycdesk {
namespace platform {

// 一个宿主进程的生命周期归属：可以没有主人（命令行起的），也可以有（桌面壳起的）。
//
// 无论有没有绑定，`stop()` 都返回一个可用的原子——调用方把它交给 `HostConfig::stop_requested`，
// 于是"外部要求停"与"父进程没了"是同一个信号，会话循环里只有一条判定。
class ParentLifetime {
 public:
  ParentLifetime() = default;
  ParentLifetime(const ParentLifetime&) = delete;
  ParentLifetime& operator=(const ParentLifetime&) = delete;
  ~ParentLifetime() { Disarm(); }

  // 开始观察 parent_pid。返回 false = 这次没绑上（参数不对 / 拿不到父进程句柄），
  // 调用方据此降级并留证据，**不要**因此拒绝启动：少一层保护不是被控不能用。
  //
  // 父进程在调用时就已经不存在时，回调会在后台线程上立刻触发一次 —— 宿主本来就没有主人，
  // 早一点收工比晚一点好。
  bool Arm(int parent_pid) {
    if (armed_) {
      return true;
    }
    const bool started = watch_.Start(parent_pid, [this]() {
      stop_.store(true);
      // 单行、机读：复盘时要能回答"这个宿主为什么自己退了"。验收脚本按这一行对账。
      std::printf("host_parent_watch state=gone action=shutdown\n");
      std::fflush(stdout);
    });
    if (started) {
      armed_ = true;
      std::printf("host_parent_watch parent_pid=%d state=armed\n", parent_pid);
    } else {
      // 绑不上的证据必须留下，否则"这次为什么又留了个孤儿"在日志里查不到。
      std::fprintf(stderr, "host: 无法监视父进程 %d，本宿主不会随它退出\n", parent_pid);
    }
    std::fflush(stdout);
    return started;
  }

  // 停止观察（幂等）。正常收工前调它，免得后台线程在调用方的栈帧没了之后还去碰回调。
  void Disarm() {
    watch_.Stop();
    armed_ = false;
  }

  // 交给 HostConfig::stop_requested。
  std::atomic<bool>* stop() { return &stop_; }

  // 父进程确实没了（或外部已置位）。只读快照，供宿主壳在收工前打证据行。
  bool stop_requested() const { return stop_.load(); }

  bool armed() const { return armed_; }

 private:
  std::atomic<bool> stop_{false};
  ParentProcessWatch watch_;
  bool armed_{false};
};

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_PLATFORM_PARENT_LIFETIME_HPP_
