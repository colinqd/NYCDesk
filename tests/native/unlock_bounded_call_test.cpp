// 「可能永不返回」的调用：超时后状态必须由工作线程续命，调用方不被卡住（NYCD-352 F-02）。
//
// 对应 PrintWindowBounded 原来的缺陷：State 在栈上、线程 detach 后超时直接返回，
// 工作线程随后写已出栈的 State 并对调用方马上释放的 DC 调 PrintWindow。这里用可注入的
// 假调用覆盖超时分支：超时返回后工作线程仍能安全写自己的结果，且状态在它结束前一直活着、
// 结束后才释放。

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include "mini_test.hpp"
#include "nycdesk/unlock/bounded_call.hpp"

namespace {

using nycdesk::unlock::BoundedCallOutcome;
using nycdesk::unlock::BoundedCallResult;
using nycdesk::unlock::RunBoundedDetached;

struct Gate {
  std::mutex mutex;
  std::condition_variable cv;
  bool open{false};
};

}  // namespace

TEST(unlock_bounded_call_returns_ok_and_error) {
  const BoundedCallResult ok = RunBoundedDetached([]() { return std::make_pair(true, 0u); }, 1000);
  CHECK(ok.outcome == BoundedCallOutcome::kOk);
  CHECK_EQ(ok.error, std::uint32_t{0});
  const BoundedCallResult failed =
      RunBoundedDetached([]() { return std::make_pair(false, 5u); }, 1000);
  CHECK(failed.outcome == BoundedCallOutcome::kFailed);
  CHECK_EQ(failed.error, std::uint32_t{5});
}

TEST(unlock_bounded_call_timeout_keeps_worker_state_alive) {
  auto gate = std::make_shared<Gate>();
  auto state = std::make_shared<std::atomic<int>>(0);
  std::weak_ptr<std::atomic<int>> weak_state = state;
  const auto started = std::chrono::steady_clock::now();
  const BoundedCallResult result = RunBoundedDetached(
      [gate, state]() {
        std::unique_lock<std::mutex> lock(gate->mutex);
        gate->cv.wait(lock, [&gate]() { return gate->open; });
        state->store(7);
        return std::make_pair(true, 0u);
      },
      50);
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - started)
                           .count();
  CHECK(result.outcome == BoundedCallOutcome::kTimeout);
  CHECK(elapsed < 1000);
  // 超时返回后工作线程还活着：它捕获的状态必须仍然有效（shared_ptr 续命）。
  CHECK(!weak_state.expired());
  state.reset();  // 测试自己放手：只剩工作线程那一份
  CHECK(!weak_state.expired());
  {
    std::lock_guard<std::mutex> lock(gate->mutex);
    gate->open = true;
  }
  gate->cv.notify_all();
  // 等工作线程结束：状态被它写完后，最后一个引用释放，weak_ptr 才过期。
  for (int i = 0; i < 200 && !weak_state.expired(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(weak_state.expired());
}
