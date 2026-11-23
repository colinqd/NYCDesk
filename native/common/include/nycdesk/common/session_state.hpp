// 会话状态机（直连与信令共用唯一一份）。
//
// 五个状态是**链路阶段**，三类标志位是**正交事实**。两者必须分开：
// 「Active + peer_locked」是合法状态（正在投屏但对方锁屏了），
// 如果把它建模成第六个状态，就会和「正在连接」「已关闭」的判定互相打架。
//
//   Idle → Connecting → Authenticating → Active → Closed
//                          └ AuthFailed ─────────────┘
//
// 非法事件返回 Status::InvalidArgument 且**状态不变**（不做「猜意图」的自动纠正）。
// Closed 之后除 Reset 外一律拒绝 —— 已关闭的会话不允许被迟到的包复活。

#ifndef NYCDESK_COMMON_SESSION_STATE_HPP_
#define NYCDESK_COMMON_SESSION_STATE_HPP_

#include <cstdint>
#include <functional>

#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {

enum class SessionState : std::uint8_t {
  Idle = 0,
  Connecting = 1,
  Authenticating = 2,
  Active = 3,
  Closed = 4,
};

enum class SessionEvent : std::uint8_t {
  Connect = 0,
  HelloOk = 1,
  AuthOk = 2,
  AuthFailed = 3,
  StartOk = 4,
  PeerLocked = 5,
  PeerUnlocked = 6,
  PeerHeadless = 7,
  CaptureDegraded = 8,
  CaptureRecovered = 9,
  Bye = 10,
  Timeout = 11,
  Reset = 12,
};

const char* SessionStateName(SessionState state) noexcept;
const char* SessionEventName(SessionEvent event) noexcept;

struct SessionFlags {
  bool peer_locked{false};
  bool peer_headless{false};
  bool capture_degraded{false};
  bool reconnecting{false};
  protocol::ProfileId profile{protocol::ProfileId::Office};
  std::uint8_t misses{0};
};

struct Transition {
  Status status{Status::Ok};
  SessionState from{SessionState::Idle};
  SessionState to{SessionState::Idle};
};

class SessionMachine {
 public:
  using Hook = std::function<void(SessionState from, SessionState to, SessionEvent)>;

  explicit SessionMachine(Hook hook = Hook{});

  Transition Dispatch(SessionEvent event, std::uint64_t now_ms);

  SessionState state() const noexcept { return state_; }
  const SessionFlags& flags() const noexcept { return flags_; }

  // 心跳窗口推进：每 heartbeat_ms 记一次 miss，累计 heartbeat_miss 次即 Timeout。
  // 返回本次是否触发了超时（只会返回一次 true）。
  bool TickHeartbeat(std::uint64_t now_ms);

  // 强制回到 Idle（连 flags 一起清）。
  void Reset();

 private:
  bool Apply(SessionEvent event, std::uint64_t now_ms);

  SessionState state_{SessionState::Idle};
  SessionFlags flags_{};
  Hook hook_{};
  std::uint64_t last_tick_ms_{0};
  bool has_tick_{false};
  bool timeout_fired_{false};
};

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_SESSION_STATE_HPP_
