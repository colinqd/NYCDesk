// 一次可重试线程启动的同步状态（NYCD-351 N-08）。
// 为什么单独放 common：重试时旧线程可能被 detach，必须各自持有独立状态，否则旧线程
// 会把下一次尝试的 ready 提前置位；同步原语本身与平台无关。

#ifndef NYCDESK_COMMON_ATTEMPT_THREAD_HPP_
#define NYCDESK_COMMON_ATTEMPT_THREAD_HPP_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace nycdesk {

class AttemptThread {
 public:
  using Body = std::function<void(AttemptThread&)>;

  bool Start(Body body) {
    if (thread_.joinable()) {
      return false;
    }
    try {
      thread_ = std::thread([this, body = std::move(body)]() {
        body(*this);
        MarkExited();
      });
      return true;
    } catch (...) {
      return false;
    }
  }

  void MarkReady() {
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      ready_ = true;
    }
    cv_.notify_all();
  }

  void MarkExited() {
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      exited_ = true;
    }
    cv_.notify_all();
  }

  bool WaitReady(std::uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this] { return ready_; });
  }

  bool stop_requested() const { return stop_.load(); }

  // 请求停止并等线程退出；超时则 detach（线程仍持有自己的 shared_ptr 状态）。
  void Stop(const std::function<void()>& request_stop, std::uint32_t timeout_ms) {
    stop_.store(true);
    if (request_stop) {
      request_stop();
    }
    bool exited = false;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      exited = cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this] { return exited_; });
    }
    if (thread_.joinable()) {
      if (exited) {
        thread_.join();
      } else {
        thread_.detach();
      }
    }
  }

 private:
  std::atomic<bool> stop_{false};
  std::mutex mutex_;
  std::condition_variable cv_;
  bool ready_{false};
  bool exited_{false};
  std::thread thread_;
};

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_ATTEMPT_THREAD_HPP_
