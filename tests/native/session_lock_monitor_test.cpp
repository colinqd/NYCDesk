// 会话锁状态观察（schema_rev 13）：平台线程报变化 → 去重 → 会话层取走。
//
// 这一层值得单独一套假后端用例，理由与隐私遮罩那套同源，但侧重不同：
//   * 真后端只有 Windows 有，而这里要钉住的三件事全是纯逻辑；
//   * 「未知」与「解锁」必须能分开。混成一个 bool 的后果是会话刚建立时客户端先显示
//     「控制可用」，等第一次上报才变 —— 用户看到的是闪一下，而后台看到的是「推送正常」；
//   * 同值重复必须去重：轮询兜底每 500ms 报一次同一个值，不去重就是每秒一条推送。
#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/session/session_control.hpp"

namespace {

using nycdesk::Status;
using nycdesk::session::PrivacyScreenResult;
using nycdesk::session::SessionControlBackend;
using nycdesk::session::SessionLockMonitor;

// 假后端：把「平台层何时上报、上报什么」变成用例可以拨的旋钮。
class FakeLockBackend final : public SessionControlBackend {
 public:
  Status LockScreen(std::uint32_t* /*os_error*/) override { return Status::Ok; }
  Status SetPrivacyScreen(bool /*enabled*/, bool /*block_input*/,
                          PrivacyScreenResult* /*result*/) override {
    return Status::Ok;
  }

  Status WatchLockState(LockStateListener listener) override {
    ++watch_calls;
    if (!supported) {
      return Status::NotSupported;
    }
    listener_ = std::move(listener);
    if (report_initial) {
      // 真后端在 WatchLockState 返回**之前**就报了初始状态（Windows 的查询是同步做的），
      // 用例必须按这个顺序跑，否则会漏掉「Start 返回时 known() 就该是真」这条约定。
      Emit(initial_locked);
    }
    return Status::Ok;
  }

  bool LockStateWatchPolls() const override { return polls; }

  void UnwatchLockState() override {
    ++unwatch_calls;
    listener_ = nullptr;
  }

  void Emit(bool locked) {
    if (listener_) {
      listener_(locked);
    }
  }

  int watch_calls{0};
  int unwatch_calls{0};
  bool supported{true};
  bool polls{false};
  bool report_initial{true};
  bool initial_locked{false};

 private:
  LockStateListener listener_;
};

}  // namespace

// 没有后端 = 本端没有这条能力：必须如实说「观察没起来」，而不是假装在观察。
// 假装在观察的代价是会话层以为「状态会自己来」，客户端于是永远等不到复原。
TEST(session_lock_monitor_without_backend_never_starts) {
  SessionLockMonitor monitor(nullptr);
  int calls = 0;
  CHECK(!monitor.Start([&calls](bool) { ++calls; }));
  CHECK(!monitor.watching());
  CHECK(!monitor.known());
  CHECK(!monitor.locked());
  monitor.Stop();  // 幂等
  CHECK(!monitor.watching());
}

TEST(session_lock_monitor_unsupported_backend_reports_not_watching) {
  FakeLockBackend backend;
  backend.supported = false;
  SessionLockMonitor monitor(&backend);
  int calls = 0;
  CHECK(!monitor.Start([&calls](bool) { ++calls; }));
  CHECK(!monitor.watching());
  CHECK(!monitor.known());
  CHECK_EQ(backend.watch_calls, 1);
  // 平台层没接：不许替它补一次 Unwatch（那会把「未登记」记成一条多余的注销日志）。
  monitor.Stop();
  CHECK_EQ(backend.unwatch_calls, 0);
}

// Start 返回时就必须知道当前状态：客户端一建链就要决定「已锁屏 / 可控制」，
// 等第一次变化才告诉它，等于让它在不知道的窗口里猜。
TEST(session_lock_monitor_reports_initial_state_before_returning) {
  FakeLockBackend backend;
  backend.initial_locked = true;
  SessionLockMonitor monitor(&backend);
  std::vector<bool> seen;
  CHECK(monitor.Start([&seen](bool locked) { seen.push_back(locked); }));
  CHECK(monitor.watching());
  CHECK(monitor.known());
  CHECK(monitor.locked());
  CHECK_EQ(seen.size(), 1U);
  CHECK(seen.empty() || seen[0]);
}

TEST(session_lock_monitor_dedupes_repeated_values) {
  FakeLockBackend backend;
  SessionLockMonitor monitor(&backend);
  std::vector<bool> seen;
  CHECK(monitor.Start([&seen](bool locked) { seen.push_back(locked); }));
  CHECK_EQ(seen.size(), 1U);  // 初始 false

  backend.Emit(false);  // 轮询兜底：同一个值反复来
  backend.Emit(false);
  CHECK_EQ(seen.size(), 1U);

  backend.Emit(true);
  CHECK_EQ(seen.size(), 2U);
  CHECK(monitor.locked());

  backend.Emit(true);
  CHECK_EQ(seen.size(), 2U);

  backend.Emit(false);
  CHECK_EQ(seen.size(), 3U);
  CHECK(!monitor.locked());
  CHECK(seen[2] == false);
}

// 会话结束必须真的注销：平台线程继续回调一个已销毁的监视器，是退出路径上最典型的
// use-after-free，而且只在「恰好锁屏/解锁」那一刻爆发，平时测不出来。
TEST(session_lock_monitor_stop_unwatches_once_and_ignores_late_reports) {
  FakeLockBackend backend;
  SessionLockMonitor monitor(&backend);
  int calls = 0;
  CHECK(monitor.Start([&calls](bool) { ++calls; }));
  CHECK_EQ(calls, 1);

  monitor.Stop();
  CHECK(!monitor.watching());
  CHECK_EQ(backend.unwatch_calls, 1);

  monitor.Stop();  // 幂等
  CHECK_EQ(backend.unwatch_calls, 1);

  // 注销之后平台层再报（迟到的回调）不许进到会话层：后端的 listener 已经被清掉，
  // 这里证明那条迟到上报真的不会漏过来。
  backend.Emit(true);
  CHECK_EQ(calls, 1);
}

// 析构也要停：宿主是「一条会话一个 runner」，忘了停就是每条会话漏一条平台线程。
TEST(session_lock_monitor_destructor_unwatches) {
  FakeLockBackend backend;
  {
    SessionLockMonitor monitor(&backend);
    CHECK(monitor.Start([](bool) {}));
    CHECK_EQ(backend.unwatch_calls, 0);
  }
  CHECK_EQ(backend.unwatch_calls, 1);
}
