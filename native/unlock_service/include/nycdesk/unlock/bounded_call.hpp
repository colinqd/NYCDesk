// 「可能永远不返回」的调用：工作线程持共享状态，调用方只等有界时间（纯逻辑）。
//
// 为什么需要：`PrintWindow` 内部是 `SendMessage(WM_PRINT)`，目标窗口的 UI 线程不处理
// 消息就永远不返回（安全桌面切换/解锁时 LogonUI 正好会这样）。把它放到工作线程上
// 只能解决「调用方不被卡住」，不能解决「超时后工作线程还会碰调用方马上释放的对象」：
// 所以状态必须由 shared_ptr 续命，且调用方在超时后**不得释放**工作线程会访问的任何
// 资源（例如 GDI 的 DC/DIB）—— 那些对象随短命助手进程一起消失。
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace nycdesk::unlock {

enum class BoundedCallOutcome {
  kOk,       // 工作线程在时限内返回，且 fn 报告成功
  kFailed,   // 工作线程在时限内返回，fn 报告失败（error 是它的错误码）
  kTimeout,  // 时限内没返回：工作线程可能仍在跑，fn 捕获的对象必须继续存活
};

struct BoundedCallResult {
  BoundedCallOutcome outcome{BoundedCallOutcome::kTimeout};
  std::uint32_t error{0};
};

// 在 detached 线程上执行 fn（返回 {ok, error}），最多等 timeout_ms。
// 超时后不回收线程（TerminateThread 会弄坏它正抱着的 GDI 对象），也不释放 fn 捕获的
// 任何对象：调用方必须把「超时路径」与「正常路径」的资源清理彻底分开。
template <typename Fn>
BoundedCallResult RunBoundedDetached(Fn fn, std::uint32_t timeout_ms) {
  struct Shared {
    std::mutex mutex;
    std::condition_variable cv;
    bool done{false};
    bool ok{false};
    std::uint32_t error{0};
  };
  auto shared = std::make_shared<Shared>();
  try {
    std::thread worker([shared, fn = std::move(fn)]() mutable {
      bool ok = false;
      std::uint32_t error = 0;
      try {
        const std::pair<bool, std::uint32_t> result = fn();
        ok = result.first;
        error = result.second;
      } catch (...) {
        ok = false;
        error = 0;
      }
      {
        std::lock_guard<std::mutex> lock(shared->mutex);
        shared->ok = ok;
        shared->error = error;
        shared->done = true;
      }
      shared->cv.notify_all();
    });
    worker.detach();
  } catch (...) {
    return BoundedCallResult{BoundedCallOutcome::kFailed, 0};
  }
  std::unique_lock<std::mutex> lock(shared->mutex);
  if (!shared->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                           [&shared]() { return shared->done; })) {
    return BoundedCallResult{BoundedCallOutcome::kTimeout, 0};
  }
  return BoundedCallResult{shared->ok ? BoundedCallOutcome::kOk : BoundedCallOutcome::kFailed,
                           shared->error};
}

}  // namespace nycdesk::unlock
