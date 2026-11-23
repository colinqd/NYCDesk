// 会话状态机实现。
//
// 心跳窗口的长度与次数**来自生成物**（protocol::kHeartbeatMs / kHeartbeatMiss），
// 不在这里写 3000/3 —— 否则改协议时这里就是第二个事实源。

#include "nycdesk/common/session_state.hpp"

namespace nycdesk {
namespace {

constexpr std::uint64_t kHeartbeatMs = static_cast<std::uint64_t>(protocol::kHeartbeatMs);
constexpr std::uint8_t kHeartbeatMiss = static_cast<std::uint8_t>(protocol::kHeartbeatMiss);

bool IsFlagEvent(SessionEvent event) noexcept {
  switch (event) {
    case SessionEvent::PeerLocked:
    case SessionEvent::PeerUnlocked:
    case SessionEvent::PeerHeadless:
    case SessionEvent::CaptureDegraded:
    case SessionEvent::CaptureRecovered:
      return true;
    default:
      return false;
  }
}

}  // namespace

const char* SessionStateName(SessionState state) noexcept {
  switch (state) {
    case SessionState::Idle:
      return "Idle";
    case SessionState::Connecting:
      return "Connecting";
    case SessionState::Authenticating:
      return "Authenticating";
    case SessionState::Active:
      return "Active";
    case SessionState::Closed:
      return "Closed";
  }
  return "Unknown";
}

const char* SessionEventName(SessionEvent event) noexcept {
  switch (event) {
    case SessionEvent::Connect:
      return "Connect";
    case SessionEvent::HelloOk:
      return "HelloOk";
    case SessionEvent::AuthOk:
      return "AuthOk";
    case SessionEvent::AuthFailed:
      return "AuthFailed";
    case SessionEvent::StartOk:
      return "StartOk";
    case SessionEvent::PeerLocked:
      return "PeerLocked";
    case SessionEvent::PeerUnlocked:
      return "PeerUnlocked";
    case SessionEvent::PeerHeadless:
      return "PeerHeadless";
    case SessionEvent::CaptureDegraded:
      return "CaptureDegraded";
    case SessionEvent::CaptureRecovered:
      return "CaptureRecovered";
    case SessionEvent::Bye:
      return "Bye";
    case SessionEvent::Timeout:
      return "Timeout";
    case SessionEvent::Reset:
      return "Reset";
  }
  return "Unknown";
}

SessionMachine::SessionMachine(Hook hook) : hook_(std::move(hook)) {}

void SessionMachine::Reset() {
  state_ = SessionState::Idle;
  flags_ = SessionFlags{};
  last_tick_ms_ = 0;
  has_tick_ = false;
  timeout_fired_ = false;
}

bool SessionMachine::Apply(SessionEvent event, std::uint64_t now_ms) {
  const SessionState from = state_;
  SessionState to = from;

  // Reset 在任何状态都合法（唯一的"逃生门"）。
  if (event == SessionEvent::Reset) {
    Reset();
    if (hook_) {
      hook_(from, SessionState::Idle, event);
    }
    return true;
  }

  if (state_ == SessionState::Closed) {
    return false;  // 已关闭：迟到的包不许复活会话
  }

  // 正交标志位：只改 flags，不改状态；任何非 Closed 状态都允许。
  if (IsFlagEvent(event)) {
    switch (event) {
      case SessionEvent::PeerLocked:
        flags_.peer_locked = true;
        break;
      case SessionEvent::PeerUnlocked:
        flags_.peer_locked = false;
        break;
      case SessionEvent::PeerHeadless:
        flags_.peer_headless = true;
        break;
      case SessionEvent::CaptureDegraded:
        flags_.capture_degraded = true;
        break;
      case SessionEvent::CaptureRecovered:
        flags_.capture_degraded = false;
        flags_.peer_headless = false;
        break;
      default:
        break;
    }
    // 任何成功处理的事件都证明链路有活动，重置心跳窗口（否则「只有标志事件」的会话会被误判超时）。
    last_tick_ms_ = now_ms;
    has_tick_ = true;
    flags_.misses = 0;
    if (hook_) {
      hook_(from, to, event);
    }
    return true;
  }

  switch (event) {
    case SessionEvent::Connect:
      if (from != SessionState::Idle) {
        return false;
      }
      to = SessionState::Connecting;
      break;

    case SessionEvent::HelloOk:
      if (from != SessionState::Connecting) {
        return false;
      }
      to = SessionState::Authenticating;
      break;

    case SessionEvent::AuthOk:
      if (from != SessionState::Authenticating) {
        return false;
      }
      to = SessionState::Active;
      break;

    case SessionEvent::StartOk:
      // START 是认证通过后的确认；不在 Active 里就说明对端乱序，按非法处理。
      if (from != SessionState::Active) {
        return false;
      }
      to = SessionState::Active;
      break;

    case SessionEvent::AuthFailed:
      if (from != SessionState::Authenticating) {
        return false;
      }
      to = SessionState::Closed;
      break;

    case SessionEvent::Bye:
      if (from == SessionState::Idle || from == SessionState::Closed) {
        return false;
      }
      to = SessionState::Closed;
      break;

    case SessionEvent::Timeout:
      if (from == SessionState::Idle) {
        return false;
      }
      to = SessionState::Closed;
      break;

    default:
      return false;
  }

  state_ = to;
  // 任何有效事件都算「链路有活动」，重置心跳窗口。
  last_tick_ms_ = now_ms;
  has_tick_ = true;
  flags_.misses = 0;
  if (to != SessionState::Closed) {
    timeout_fired_ = false;
  }
  if (hook_) {
    hook_(from, to, event);
  }
  return true;
}

Transition SessionMachine::Dispatch(SessionEvent event, std::uint64_t now_ms) {
  Transition transition;
  transition.from = state_;
  transition.to = state_;
  const bool applied = Apply(event, now_ms);
  transition.to = state_;
  transition.status = applied ? Status::Ok : Status::InvalidArgument;
  return transition;
}

bool SessionMachine::TickHeartbeat(std::uint64_t now_ms) {
  if (state_ == SessionState::Idle || state_ == SessionState::Closed) {
    return false;  // 没有活跃链路就没有心跳
  }
  if (!has_tick_) {
    last_tick_ms_ = now_ms;
    has_tick_ = true;
    return false;
  }
  if (now_ms < last_tick_ms_) {
    last_tick_ms_ = now_ms;  // 时钟回退（FakeClock 重置）不当作超时
    return false;
  }

  const std::uint64_t elapsed = now_ms - last_tick_ms_;
  if (elapsed < kHeartbeatMs) {
    return false;
  }

  const std::uint64_t windows = elapsed / kHeartbeatMs;
  last_tick_ms_ += windows * kHeartbeatMs;
  const std::uint64_t bumped = static_cast<std::uint64_t>(flags_.misses) + windows;
  flags_.misses = bumped > 255 ? static_cast<std::uint8_t>(255) : static_cast<std::uint8_t>(bumped);

  if (flags_.misses < kHeartbeatMiss || timeout_fired_) {
    return false;
  }

  // 真正的超时：走同一条事件通道，保证 hook 与状态转移只有一份实现。
  timeout_fired_ = true;
  const SessionState from = state_;
  state_ = SessionState::Closed;
  if (hook_) {
    hook_(from, SessionState::Closed, SessionEvent::Timeout);
  }
  return true;
}

}  // namespace nycdesk
