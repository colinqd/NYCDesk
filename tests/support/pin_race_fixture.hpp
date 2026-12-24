// 并发首连类用例的公共夹具（pin_store / session_pin）。
//
// 为什么抽出来：三个用例（同 pin 首连、不同 pin 冲突、RecordSessionPin 的 first_use）
// 的公共段完全同构 —— 屏障 + N 线程 + 计数 + 第一个错误码。每个用例再贴一遍就是
// 「测试夹具复制粘贴」，dup 门禁按 token 计会直接抓到（NYCD-350 F-07 新增用例时实测）。

#ifndef NYCDESK_TESTS_PIN_RACE_FIXTURE_HPP_
#define NYCDESK_TESTS_PIN_RACE_FIXTURE_HPP_

#include <atomic>
#include <cstddef>
#include <thread>
#include <vector>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace test {

struct PinRaceOutcome {
  int ok{0};
  int matched{0};
  int first_use{0};
  // 第一个非 Ok 的 Status（0 = 没有）。断言失败时把状态名打出来 ——
  // 只报「7 != 8」查不出是哪个阶段失败，白跑一轮。
  int first_error{0};
};

// 同时起跑 threads 个线程，每个线程调用 body(index, &matched, &first_use)。
template <typename Body>
PinRaceOutcome RunConcurrentPinRace(int threads, Body body) {
  std::atomic<int> ready{0};
  std::atomic<bool> go{false};
  std::atomic<int> ok_count{0};
  std::atomic<int> matched_count{0};
  std::atomic<int> first_use_count{0};
  std::atomic<int> first_error{0};
  std::vector<std::thread> workers;
  workers.reserve(static_cast<std::size_t>(threads));
  for (int index = 0; index < threads; ++index) {
    workers.emplace_back([&, index]() {
      ready.fetch_add(1);
      while (!go.load()) {
        std::this_thread::yield();
      }
      bool matched = false;
      bool first_use = false;
      const Status status = body(index, &matched, &first_use);
      if (IsOk(status)) {
        ok_count.fetch_add(1);
        if (matched) {
          matched_count.fetch_add(1);
        }
        if (first_use) {
          first_use_count.fetch_add(1);
        }
      } else {
        int expected = 0;
        first_error.compare_exchange_strong(expected, static_cast<int>(status));
      }
    });
  }
  while (ready.load() < threads) {
    std::this_thread::yield();
  }
  go.store(true);
  for (std::thread& worker : workers) {
    worker.join();
  }
  PinRaceOutcome outcome;
  outcome.ok = ok_count.load();
  outcome.matched = matched_count.load();
  outcome.first_use = first_use_count.load();
  outcome.first_error = first_error.load();
  return outcome;
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_PIN_RACE_FIXTURE_HPP_
