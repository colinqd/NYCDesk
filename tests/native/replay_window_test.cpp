// 64 位滑动窗口重放防护测试。
//
// 重点钉住三个边界：窗口内首次接受、窗口内重复拒绝、窗口外（>=64）判太旧。

#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/crypto/replay_window.hpp"

namespace {

using nycdesk::crypto::ReplayWindow;

}  // namespace

TEST(replay_window_accepts_in_order) {
  ReplayWindow window;
  for (std::uint64_t seq = 0; seq < 70; ++seq) {
    CHECK(window.Accept(seq));
  }
  CHECK_EQ(window.accepted(), static_cast<std::uint64_t>(70));
  CHECK_EQ(window.duplicates(), static_cast<std::uint64_t>(0));
  CHECK_EQ(window.too_old(), static_cast<std::uint64_t>(0));
}

TEST(replay_window_rejects_duplicates_and_old) {
  ReplayWindow window;
  CHECK(window.Accept(0));
  CHECK(!window.Accept(0));  // 重复
  CHECK(window.Accept(1));
  CHECK(window.Accept(100));  // 大跳变：窗口整体右移
  CHECK(!window.Accept(100));  // 重复
  CHECK(window.Accept(37));    // highest-63，窗口最老的一位仍有效
  CHECK(!window.Accept(37));   // 重复
  CHECK(!window.Accept(36));   // highest-64，刚好掉出窗口
  CHECK(window.Accept(99));    // 乱序但在窗口内
  CHECK(window.Accept(101));   // 前进一格

  CHECK_EQ(window.accepted(), static_cast<std::uint64_t>(6));
  CHECK_EQ(window.duplicates(), static_cast<std::uint64_t>(3));
  CHECK_EQ(window.too_old(), static_cast<std::uint64_t>(1));
}

TEST(replay_window_jump_clears_old_bits) {
  ReplayWindow window;
  CHECK(window.Accept(1000));
  CHECK(!window.Accept(936));  // 1000-64
  CHECK(window.Accept(937));   // 1000-63
  CHECK(!window.Accept(937));
  CHECK_EQ(window.accepted(), static_cast<std::uint64_t>(2));
  CHECK_EQ(window.duplicates(), static_cast<std::uint64_t>(1));
  CHECK_EQ(window.too_old(), static_cast<std::uint64_t>(1));
}

TEST(replay_window_reset_clears_state_and_counters) {
  ReplayWindow window;
  CHECK(window.Accept(5));
  CHECK(window.Accept(6));
  CHECK(!window.Accept(5));
  window.Reset();
  CHECK_EQ(window.accepted(), static_cast<std::uint64_t>(0));
  CHECK_EQ(window.duplicates(), static_cast<std::uint64_t>(0));
  CHECK_EQ(window.too_old(), static_cast<std::uint64_t>(0));
  CHECK(window.Accept(5));  // Reset 后同一序号可再次接受
}
