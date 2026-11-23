// B4 会话状态机单测：5 态全覆盖 + 正交标志位 + 心跳超时只触发一次。

#include <cstdint>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/session_state.hpp"

namespace {

using nycdesk::SessionEvent;
using nycdesk::SessionMachine;
using nycdesk::SessionState;
using nycdesk::Status;
using nycdesk::Transition;

// 记录 hook 调用序列，验证「只有一份状态转移实现」。
struct HookLog {
  std::vector<SessionState> from;
  std::vector<SessionState> to;
  std::vector<SessionEvent> events;
};

Transition Dispatch(SessionMachine& machine, SessionEvent event, std::uint64_t now_ms) {
  return machine.Dispatch(event, now_ms);
}

}  // namespace

TEST(session_state_happy_path_idle_to_active) {
  HookLog log;
  SessionMachine machine([&log](SessionState from, SessionState to, SessionEvent event) {
    log.from.push_back(from);
    log.to.push_back(to);
    log.events.push_back(event);
  });

  CHECK_EQ(machine.state(), SessionState::Idle);

  Transition transition = Dispatch(machine, SessionEvent::Connect, 0);
  CHECK_EQ(transition.status, Status::Ok);
  CHECK_EQ(transition.from, SessionState::Idle);
  CHECK_EQ(transition.to, SessionState::Connecting);

  CHECK_EQ(Dispatch(machine, SessionEvent::HelloOk, 10).to, SessionState::Authenticating);
  CHECK_EQ(Dispatch(machine, SessionEvent::AuthOk, 20).to, SessionState::Active);
  // StartOk 在 Active 内是合法确认（状态不变）
  transition = Dispatch(machine, SessionEvent::StartOk, 30);
  CHECK_EQ(transition.status, Status::Ok);
  CHECK_EQ(transition.to, SessionState::Active);

  CHECK_EQ(log.events.size(), static_cast<std::size_t>(4));
  CHECK_EQ(log.events[0], SessionEvent::Connect);
  CHECK_EQ(log.events[3], SessionEvent::StartOk);
}

TEST(session_state_auth_failed_closes) {
  SessionMachine machine;
  Dispatch(machine, SessionEvent::Connect, 0);
  Dispatch(machine, SessionEvent::HelloOk, 1);
  const Transition transition = Dispatch(machine, SessionEvent::AuthFailed, 2);
  CHECK_EQ(transition.status, Status::Ok);
  CHECK_EQ(transition.to, SessionState::Closed);
  CHECK_EQ(machine.state(), SessionState::Closed);
}

TEST(session_state_timeout_closes_session) {
  SessionMachine machine;
  Dispatch(machine, SessionEvent::Connect, 0);
  CHECK_EQ(Dispatch(machine, SessionEvent::Timeout, 5).to, SessionState::Closed);
}

TEST(session_state_bye_closes_only_active_sessions) {
  SessionMachine idle;
  CHECK_EQ(Dispatch(idle, SessionEvent::Bye, 0).status, Status::InvalidArgument);  // Idle 没有会话可关

  SessionMachine machine;
  Dispatch(machine, SessionEvent::Connect, 0);
  Dispatch(machine, SessionEvent::HelloOk, 1);
  Dispatch(machine, SessionEvent::AuthOk, 2);
  CHECK_EQ(Dispatch(machine, SessionEvent::Bye, 3).to, SessionState::Closed);
}

TEST(session_state_illegal_event_keeps_state_unchanged) {
  SessionMachine machine;
  const Transition transition = Dispatch(machine, SessionEvent::HelloOk, 0);  // Idle 不能直接 HelloOk
  CHECK_EQ(transition.status, Status::InvalidArgument);
  CHECK_EQ(transition.from, SessionState::Idle);
  CHECK_EQ(transition.to, SessionState::Idle);
  CHECK_EQ(machine.state(), SessionState::Idle);
}

TEST(session_state_closed_rejects_everything_but_reset) {
  SessionMachine machine;
  Dispatch(machine, SessionEvent::Connect, 0);
  Dispatch(machine, SessionEvent::Timeout, 1);
  CHECK_EQ(machine.state(), SessionState::Closed);

  const SessionEvent rejected[] = {SessionEvent::Connect,     SessionEvent::HelloOk,       SessionEvent::AuthOk,
                                   SessionEvent::AuthFailed,  SessionEvent::StartOk,       SessionEvent::PeerLocked,
                                   SessionEvent::PeerUnlocked, SessionEvent::PeerHeadless, SessionEvent::CaptureDegraded,
                                   SessionEvent::CaptureRecovered, SessionEvent::Bye,      SessionEvent::Timeout};
  for (SessionEvent event : rejected) {
    const Transition transition = Dispatch(machine, event, 2);
    CHECK_EQ(transition.status, Status::InvalidArgument);
    CHECK_EQ(transition.to, SessionState::Closed);  // 迟到的包不许复活会话
  }

  const Transition reset = Dispatch(machine, SessionEvent::Reset, 3);
  CHECK_EQ(reset.status, Status::Ok);
  CHECK_EQ(reset.to, SessionState::Idle);
}

TEST(session_state_flags_are_orthogonal_to_state) {
  SessionMachine machine;
  Dispatch(machine, SessionEvent::Connect, 0);
  Dispatch(machine, SessionEvent::HelloOk, 1);
  Dispatch(machine, SessionEvent::AuthOk, 2);

  // Active + peer_locked 是合法组合（正在投屏但对方锁屏）
  Transition transition = Dispatch(machine, SessionEvent::PeerLocked, 3);
  CHECK_EQ(transition.status, Status::Ok);
  CHECK_EQ(transition.to, SessionState::Active);
  CHECK(machine.flags().peer_locked);
  CHECK_EQ(machine.state(), SessionState::Active);

  Dispatch(machine, SessionEvent::PeerHeadless, 4);
  CHECK(machine.flags().peer_headless);

  Dispatch(machine, SessionEvent::CaptureDegraded, 5);
  CHECK(machine.flags().capture_degraded);

  Dispatch(machine, SessionEvent::PeerUnlocked, 6);
  CHECK(!machine.flags().peer_locked);

  Dispatch(machine, SessionEvent::CaptureRecovered, 7);
  CHECK(!machine.flags().capture_degraded);
  CHECK(!machine.flags().peer_headless);  // 恢复即清无头
  CHECK_EQ(machine.state(), SessionState::Active);
}

TEST(session_state_flags_work_before_active) {
  SessionMachine machine;
  Dispatch(machine, SessionEvent::Connect, 0);
  // 握手阶段就可能收到「对方锁屏」的能力通告，不能因此被判非法。
  CHECK_EQ(Dispatch(machine, SessionEvent::PeerLocked, 1).status, Status::Ok);
  CHECK(machine.flags().peer_locked);
  CHECK_EQ(machine.state(), SessionState::Connecting);
}

TEST(session_state_heartbeat_fires_timeout_only_once) {
  SessionMachine machine;
  Dispatch(machine, SessionEvent::Connect, 0);
  Dispatch(machine, SessionEvent::HelloOk, 1000);
  Dispatch(machine, SessionEvent::AuthOk, 2000);
  CHECK_EQ(machine.state(), SessionState::Active);

  // 心跳参数来自生成物：3s × 3 次
  CHECK(!machine.TickHeartbeat(5000));   // +3s → miss 1
  CHECK(!machine.TickHeartbeat(8000));   // +3s → miss 2
  CHECK(machine.TickHeartbeat(11000));   // +3s → miss 3 → 超时
  CHECK_EQ(machine.state(), SessionState::Closed);
  CHECK_EQ(machine.flags().misses, static_cast<std::uint8_t>(3));

  // 只触发一次：后续 tick 不再返回 true，也不会重复触发 hook
  CHECK(!machine.TickHeartbeat(14000));
  CHECK(!machine.TickHeartbeat(20000));
}

TEST(session_state_heartbeat_window_resets_on_activity) {
  SessionMachine machine;
  Dispatch(machine, SessionEvent::Connect, 0);
  Dispatch(machine, SessionEvent::HelloOk, 1000);
  Dispatch(machine, SessionEvent::AuthOk, 2000);

  CHECK(!machine.TickHeartbeat(5000));  // miss 1
  CHECK(!machine.TickHeartbeat(7900));  // 还没到一个窗口
  CHECK_EQ(machine.flags().misses, static_cast<std::uint8_t>(1));

  // 任何有效事件都证明链路活着：窗口与计数清零
  Dispatch(machine, SessionEvent::StartOk, 8000);
  CHECK_EQ(machine.flags().misses, static_cast<std::uint8_t>(0));

  CHECK(!machine.TickHeartbeat(11000));  // 重新从 8000 起算 → miss 1
  CHECK_EQ(machine.flags().misses, static_cast<std::uint8_t>(1));
  CHECK_EQ(machine.state(), SessionState::Active);
}

TEST(session_state_heartbeat_ignored_when_idle_or_closed) {
  SessionMachine idle;
  CHECK(!idle.TickHeartbeat(100000));  // Idle 没有心跳
  CHECK_EQ(idle.state(), SessionState::Idle);

  SessionMachine closed;
  Dispatch(closed, SessionEvent::Connect, 0);
  Dispatch(closed, SessionEvent::HelloOk, 1);
  Dispatch(closed, SessionEvent::Timeout, 2);
  CHECK(!closed.TickHeartbeat(999999));
}

TEST(session_state_reset_clears_flags_and_state) {
  SessionMachine machine;
  Dispatch(machine, SessionEvent::Connect, 0);
  Dispatch(machine, SessionEvent::HelloOk, 1);
  Dispatch(machine, SessionEvent::AuthOk, 2);
  Dispatch(machine, SessionEvent::PeerLocked, 3);
  Dispatch(machine, SessionEvent::CaptureDegraded, 4);

  Dispatch(machine, SessionEvent::Reset, 5);
  CHECK_EQ(machine.state(), SessionState::Idle);
  CHECK(!machine.flags().peer_locked);
  CHECK(!machine.flags().capture_degraded);
  CHECK(!machine.flags().peer_headless);
  CHECK_EQ(machine.flags().misses, static_cast<std::uint8_t>(0));
}

TEST(session_state_default_profile_is_office) {
  SessionMachine machine;
  CHECK_EQ(machine.flags().profile, nycdesk::protocol::ProfileId::Office);
  CHECK(!machine.flags().reconnecting);
}

TEST(session_state_names_are_stable) {
  CHECK_EQ(std::string(nycdesk::SessionStateName(SessionState::Idle)), std::string("Idle"));
  CHECK_EQ(std::string(nycdesk::SessionStateName(SessionState::Connecting)), std::string("Connecting"));
  CHECK_EQ(std::string(nycdesk::SessionStateName(SessionState::Authenticating)), std::string("Authenticating"));
  CHECK_EQ(std::string(nycdesk::SessionStateName(SessionState::Active)), std::string("Active"));
  CHECK_EQ(std::string(nycdesk::SessionStateName(SessionState::Closed)), std::string("Closed"));
  CHECK_EQ(std::string(nycdesk::SessionEventName(SessionEvent::AuthFailed)), std::string("AuthFailed"));
  CHECK_EQ(std::string(nycdesk::SessionEventName(SessionEvent::Reset)), std::string("Reset"));
}
