// 轮询等待谓词成立（测试用）。
//
// 为什么抽到 support：文件通道用例与宿主 --send-file 用例都要等后台线程把状态推到
// 目标值，各写一份轮询循环正是 dup 门禁要挡的事（CREW 2026-12-01）。

#ifndef NYCDESK_TESTS_POLL_UNTIL_HPP_
#define NYCDESK_TESTS_POLL_UNTIL_HPP_

#include <chrono>
#include <cstdint>
#include <functional>
#include <thread>

namespace nycdesk {
namespace test {

inline bool WaitUntil(const std::function<bool()>& predicate, std::uint32_t timeout_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return predicate();
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_POLL_UNTIL_HPP_
