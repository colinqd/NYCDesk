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

// 从 [began] 到现在的毫秒数（用例的 elapsed_ms / waited_ms 字段共用一处口径）。
inline std::uint64_t ElapsedMs(std::chrono::steady_clock::time_point began) {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began)
          .count());
}

// 墙钟毫秒（票据 expires_at_ms 这类绝对值用；判定不读系统时钟）。
inline std::uint64_t WallNowMs() {
  const auto now = std::chrono::time_point_cast<std::chrono::milliseconds>(
      std::chrono::system_clock::now());
  return static_cast<std::uint64_t>(now.time_since_epoch().count());
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_POLL_UNTIL_HPP_
