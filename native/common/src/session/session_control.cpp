#include "nycdesk/session/session_control.hpp"

#include "nycdesk/common/zeroize.hpp"
#include "nycdesk/errors_gen.hpp"

#include <string_view>

namespace nycdesk {
namespace session {

const char* PrivacyScreenOutcomeName(PrivacyScreenOutcome outcome) noexcept {
  switch (outcome) {
    case PrivacyScreenOutcome::Applied:
      return "applied";
    case PrivacyScreenOutcome::Degraded:
      return "degraded";
    case PrivacyScreenOutcome::Unsupported:
      return "unsupported";
    case PrivacyScreenOutcome::Failed:
      return "failed";
  }
  return "unknown";
}

const char* LockShareFailureName(LockShareFailure failure) noexcept {
  switch (failure) {
    case LockShareFailure::None:
      return "none";
    case LockShareFailure::ServiceUnavailable:
      return "service_unavailable";
    case LockShareFailure::ServiceBusy:
      return "service_busy";
    case LockShareFailure::ServiceTooOld:
      return "service_too_old";
    case LockShareFailure::Local:
      return "local";
  }
  return "unknown";
}

const char* UnlockResultName(UnlockResult result) noexcept {
  switch (result) {
    case UnlockResult::Unlocked:
      return "unlocked";
    case UnlockResult::WrongPassword:
      return "wrong_password";
    case UnlockResult::NotLocked:
      return "not_locked";
    case UnlockResult::Unavailable:
      return "unavailable";
    case UnlockResult::Disabled:
      return "disabled";
    case UnlockResult::Failed:
      return "failed";
    case UnlockResult::NotSupported:
      return "not_supported";
    case UnlockResult::Busy:
      return "busy";
  }
  return "unknown";
}

PrivacyScreenControl::PrivacyScreenControl(SessionControlBackend* backend) : backend_(backend) {}

PrivacyScreenControl::~PrivacyScreenControl() {
  // 析构也走 Shutdown：进程正常收尾时这条路径最容易被忘掉，而忘了的后果是用户的
  // 屏幕上留着一层擦不掉的黑色窗口（窗口本身归进程，进程没了才会一起没）。
  Shutdown();
}

PrivacyScreenControl::Update PrivacyScreenControl::Set(bool enabled, bool block_input) {
  Update update;
  update.enabled = active_;
  update.block_input = block_input;
  update.input_blocked = input_blocked_;
  if (backend_ == nullptr) {
    // 没有平台实现时**不能**假装成功：主控端会据此显示「隐私屏已开启」，
    // 而被控端屏幕上一片正常 —— 用户以为防住了旁人，其实什么都没有。
    update.ok = !enabled;
    update.outcome = enabled ? PrivacyScreenOutcome::Unsupported : PrivacyScreenOutcome::Applied;
    update.enabled = false;
    update.input_blocked = false;
    active_ = false;
    capture_excluded_ = false;
    input_blocked_ = false;
    return update;
  }

  PrivacyScreenResult result{};
  // enabled=false 时 block_input 一律按 false 下传：撤遮罩必须同时撤钩子，
  // 不能因为请求里还带着 block_input=true 就把用户锁在无遮罩的键鼠禁用态里。
  const Status applied = backend_->SetPrivacyScreen(enabled, enabled && block_input, &result);
  update.outcome = result.outcome;
  update.os_error = result.os_error;
  if (enabled) {
    // 只有「真的上屏了」才算 active：Applied 与 Degraded 都表示遮罩在屏幕上，
    // 差别只在它有没有被排除出捕获。Unsupported/Failed 一律当作没上屏 ——
    // 把失败记成「遮罩在」的代价是会话结束时去撤一个不存在的窗口（撤不掉只能报错），
    // 更糟的是界面会把需求当成了事实。
    active_ = IsOk(applied) && (result.outcome == PrivacyScreenOutcome::Applied ||
                                result.outcome == PrivacyScreenOutcome::Degraded);
    capture_excluded_ = IsOk(applied) && result.outcome == PrivacyScreenOutcome::Applied;
    // 钩子只在遮罩真的上屏时才算数：遮罩失败时后端必须把钩子撤掉（否则用户既看不见
    // 又被锁住键鼠），状态机这里再兜一层，不把失败记成「键鼠已禁用」。
    input_blocked_ = active_ && result.input_blocked;
    update.ok = active_;
  } else {
    // 撤掉失败也要把本端的事实改掉：用户要求的是「不要遮罩」，平台层撤不掉是它的
    // 错误（会原样传给调用方），但本端不能因此继续认为「遮罩应该在」。
    active_ = false;
    capture_excluded_ = false;
    input_blocked_ = false;
    update.ok = IsOk(applied) && result.outcome == PrivacyScreenOutcome::Applied;
  }
  update.enabled = active_;
  update.capture_excluded = capture_excluded_;
  update.input_blocked = input_blocked_;
  return update;
}

SessionLockMonitor::SessionLockMonitor(SessionControlBackend* backend) : backend_(backend) {}

SessionLockMonitor::~SessionLockMonitor() {
  // 会话结束必须真的停止观察：平台线程还在回调一个已经销毁的监视器，是退出路径上
  // 最典型的 use-after-free（它只在「锁屏/解锁」这种偶发时机爆发，平时测不出来）。
  Stop();
}

bool SessionLockMonitor::Start(Listener listener) {
  if (backend_ == nullptr) {
    return false;
  }
  if (watching_) {
    return true;
  }
  // 平台层的第一次上报可能在 WatchLockState 返回之前就打进来（Windows 的初始状态查询
  // 是同步做掉的），所以这里不假设「先返回再回调」；state_ 由回调自己写。
  const Status started = backend_->WatchLockState([this, listener](bool locked) {
    const int next = locked ? 1 : 0;
    // 同值重复不算变化：轮询兜底会反复报同一个值，不去重就是每秒往客户端推一条。
    if (state_.exchange(next) == next) {
      return;
    }
    if (listener) {
      listener(locked);
    }
  });
  if (!IsOk(started)) {
    return false;
  }
  watching_ = true;
  return true;
}

void SessionLockMonitor::Stop() {
  if (!watching_ || backend_ == nullptr) {
    watching_ = false;
    return;
  }
  // UnwatchLockState 必须等到平台线程不再回调才能返回（这是本接口的约定，也是
  // 析构安全的唯一保证）；实现方偷懒就会把「会话结束」变成偶发崩溃。
  backend_->UnwatchLockState();
  watching_ = false;
}

void PrivacyScreenControl::Shutdown() {
  // 遮罩与钩子任一还在就必须走一次后端：只撤遮罩不撤钩子会把用户锁在键鼠禁用态里，
  // 只撤钩子不撤遮罩会留一层黑窗。两者由同一次 SetPrivacyScreen(false, false) 收掉。
  if ((!active_ && !input_blocked_) || backend_ == nullptr) {
    active_ = false;
    capture_excluded_ = false;
    input_blocked_ = false;
    return;
  }
  PrivacyScreenResult result{};
  (void)backend_->SetPrivacyScreen(false, false, &result);
  active_ = false;
  capture_excluded_ = false;
  input_blocked_ = false;
}

void PrivacyScreenClient::Request(bool enabled, bool block_input) {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_ = true;
  pending_enabled_ = enabled;
  pending_block_input_ = block_input;
}

bool PrivacyScreenClient::TakePending(protocol::PrivacyScreen* out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!pending_) {
    return false;
  }
  pending_ = false;
  awaiting_reply_ = true;
  pending_seq_ = next_seq_++;
  if (out != nullptr) {
    out->action = protocol::ControlAction::PrivacyScreen;
    out->seq = pending_seq_;
    out->enabled = pending_enabled_;
    out->block_input = pending_block_input_;
  }
  return true;
}

void PrivacyScreenClient::MarkPending() {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_ = true;
  // 没发出去就不算「在等回包」：否则一条无关的 VERSION_UNSUPPORTED 会被记到这次请求上。
  awaiting_reply_ = false;
}

void PrivacyScreenClient::OnAck(const protocol::PrivacyScreenAck& ack) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!awaiting_reply_ || ack.seq != pending_seq_) {
    return;
  }
  awaiting_reply_ = false;
  state_.have_state = true;
  state_.ok = ack.ok;
  state_.error_code = ack.error_code;
  state_.message = ack.message;
  state_.seq = ack.seq;
  state_.pending = false;
  if (ack.ok) {
    // 失败时保持原状态：界面显示的必须是远端**实际**的状态，不是我们想要的。
    state_.enabled = ack.enabled;
    state_.capture_excluded = ack.enabled && ack.capture_excluded;
    state_.input_blocked = ack.enabled && ack.input_blocked;
  }
}

bool PrivacyScreenClient::FailUnsupported(const std::string& message,
                                          protocol::PrivacyScreenAck* out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!awaiting_reply_) {
    return false;
  }
  awaiting_reply_ = false;
  state_.have_state = true;
  state_.ok = false;
  state_.error_code = "CAPABILITY_UNSUPPORTED";
  state_.message = message;
  state_.seq = pending_seq_;
  state_.pending = false;
  if (out != nullptr) {
    out->action = protocol::ControlAction::PrivacyScreen;
    out->seq = pending_seq_;
    out->ok = false;
    out->enabled = state_.enabled;
    out->capture_excluded = state_.capture_excluded;
    out->input_blocked = state_.input_blocked;
    out->error_code = state_.error_code;
    out->message = message;
  }
  return true;
}

bool PrivacyScreenClient::HasAwaitingReply() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return awaiting_reply_;
}

PrivacyScreenClient::Snapshot PrivacyScreenClient::snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  Snapshot copy = state_;
  copy.pending = awaiting_reply_ || pending_;
  return copy;
}

bool LockScreenClient::Request() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (pending_ || awaiting_reply_ || state_.locked) {
    return false;
  }
  pending_ = true;
  return true;
}

bool LockScreenClient::TakePending(protocol::LockScreen* out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!pending_) {
    return false;
  }
  pending_ = false;
  awaiting_reply_ = true;
  pending_seq_ = next_seq_++;
  if (out != nullptr) {
    out->action = protocol::ControlAction::LockScreen;
    out->seq = pending_seq_;
  }
  return true;
}

void LockScreenClient::MarkPending() {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_ = true;
  // 没发出去就不算「在等回包」：否则一条无关的 VERSION_UNSUPPORTED 会被记到这次请求上。
  awaiting_reply_ = false;
}

void LockScreenClient::OnAck(const protocol::LockScreenAck& ack) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!awaiting_reply_ || ack.seq != pending_seq_) {
    return;
  }
  awaiting_reply_ = false;
  state_.have_state = true;
  state_.ok = ack.ok;
  state_.lock_error = ack.lock_error;
  state_.error_code = ack.error_code;
  state_.message = ack.message;
  state_.seq = ack.seq;
  state_.pending = false;
  if (ack.ok) {
    // 失败时保持原状态：界面显示的必须是远端**实际**的状态，不是我们想要的。
    state_.locked = true;
  }
}

bool LockScreenClient::FailUnsupported(const std::string& message,
                                        protocol::LockScreenAck* out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!awaiting_reply_) {
    return false;
  }
  awaiting_reply_ = false;
  state_.have_state = true;
  state_.ok = false;
  state_.error_code = "CAPABILITY_UNSUPPORTED";
  state_.message = message;
  state_.seq = pending_seq_;
  state_.pending = false;
  if (out != nullptr) {
    out->action = protocol::ControlAction::LockScreen;
    out->seq = pending_seq_;
    out->ok = false;
    out->error_code = state_.error_code;
    out->message = message;
  }
  return true;
}

bool LockScreenClient::HasAwaitingReply() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return awaiting_reply_;
}

bool LockScreenClient::OnLockState(const protocol::LockState& state) {
  std::lock_guard<std::mutex> lock(mutex_);
  // 按「不重复」去重而不是「更大」：seq 只在宿主实例内单调，宿主重启会归零，
  // 按「更大」判会把新实例的第一条状态丢掉（NYCD-322 实测）。
  if (state.seq == last_lock_state_seq_) {
    return false;
  }
  last_lock_state_seq_ = state.seq;
  const bool locked = state.state == protocol::SessionLockState::Locked;
  const bool changed = !have_lock_state_ || state_.locked != locked;
  have_lock_state_ = true;
  state_.have_lock_state = true;
  state_.lock_state_seq = state.seq;
  state_.locked = locked;
  return changed;
}

bool LockScreenClient::OnLockShareState(const protocol::LockShareState& state) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (state.seq <= last_lock_share_seq_) {
    return false;
  }
  last_lock_share_seq_ = state.seq;
  state_.lock_share_seq = state.seq;
  state_.lock_share_state = state.state;
  state_.lock_share_reason = state.reason;
  state_.lock_share_message = state.message;
  return true;
}

LockScreenClient::Snapshot LockScreenClient::snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  Snapshot copy = state_;
  copy.pending = awaiting_reply_ || pending_;
  return copy;
}

bool UnlockServiceClient::RequestGet() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (pending_ || awaiting_reply_) {
    return false;
  }
  pending_ = true;
  pending_set_ = false;
  pending_enabled_ = false;
  return true;
}

bool UnlockServiceClient::RequestSet(bool enabled) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (pending_ || awaiting_reply_) {
    return false;
  }
  pending_ = true;
  pending_set_ = true;
  pending_enabled_ = enabled;
  return true;
}

bool UnlockServiceClient::TakePending(protocol::UnlockServiceGet* get_out,
                                      protocol::UnlockServiceSet* set_out, bool* is_set) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!pending_) {
    return false;
  }
  pending_ = false;
  awaiting_reply_ = true;
  pending_seq_ = next_seq_++;
  if (is_set != nullptr) {
    *is_set = pending_set_;
  }
  if (pending_set_) {
    if (set_out != nullptr) {
      set_out->action = protocol::ControlAction::UnlockServiceSet;
      set_out->seq = pending_seq_;
      set_out->enabled = pending_enabled_;
    }
  } else if (get_out != nullptr) {
    get_out->action = protocol::ControlAction::UnlockServiceGet;
    get_out->seq = pending_seq_;
  }
  return true;
}

void UnlockServiceClient::MarkPending() {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_ = true;
  // 没发出去就不算「在等回包」：否则一条无关的 VERSION_UNSUPPORTED 会被记到这次请求上。
  awaiting_reply_ = false;
}

void UnlockServiceClient::OnState(const protocol::UnlockServiceState& state) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!awaiting_reply_ || state.seq != pending_seq_) {
    return;
  }
  awaiting_reply_ = false;
  state_.have_state = true;
  state_.running = state.running;
  state_.available = state.available;
  state_.message = state.reason;
  state_.seq = state.seq;
  state_.pending = false;
  // 回包永远是 SCM 真值；set 没达到目标状态时只标一个错，running / available 照回包
  // 显示 —— 既不乐观置位，也不回滚成请求前的旧值。
  if (pending_set_ && state.running != pending_enabled_) {
    state_.error_code = "SET_FAILED";
  } else {
    state_.error_code.clear();
  }
}

bool UnlockServiceClient::FailUnsupported(const std::string& message,
                                          protocol::UnlockServiceState* out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!awaiting_reply_) {
    return false;
  }
  awaiting_reply_ = false;
  state_.have_state = true;
  state_.error_code = "CAPABILITY_UNSUPPORTED";
  state_.message = message;
  state_.seq = pending_seq_;
  state_.pending = false;
  if (out != nullptr) {
    out->action = protocol::ControlAction::UnlockServiceState;
    out->seq = pending_seq_;
    out->running = state_.running;
    out->available = state_.available;
    out->reason = message;
  }
  return true;
}

bool UnlockServiceClient::HasAwaitingReply() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return awaiting_reply_;
}

UnlockServiceClient::Snapshot UnlockServiceClient::snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  Snapshot copy = state_;
  copy.pending = awaiting_reply_ || pending_;
  return copy;
}

namespace {

// ack 的错误码白名单：只把已知协议码映射成固定分类，其余（含未知串）一律 Failed ——
// 绝不把对端给的任意字符串透传给界面，也绝不把未知错误码当成功。
UnlockError MapUnlockErrorCode(const std::string& code) {
  const std::string_view text(code);
  using protocol::ErrorCode;
  using protocol::ErrorCodeName;
  if (text == ErrorCodeName(ErrorCode::UnlockWrongPassword)) {
    return UnlockError::WrongPassword;
  }
  if (text == ErrorCodeName(ErrorCode::UnlockNotLocked)) {
    return UnlockError::NotLocked;
  }
  if (text == ErrorCodeName(ErrorCode::UnlockUnavailable)) {
    return UnlockError::Unavailable;
  }
  if (text == ErrorCodeName(ErrorCode::UnlockDisabled)) {
    return UnlockError::Disabled;
  }
  if (text == ErrorCodeName(ErrorCode::CapabilityUnsupported) ||
      text == ErrorCodeName(ErrorCode::VersionUnsupported)) {
    return UnlockError::Unsupported;
  }
  return UnlockError::Failed;
}

}  // namespace

UnlockClient::~UnlockClient() {
  SecureZeroString(&pending_.password);
}

bool UnlockClient::Request(std::string password, std::uint32_t* out_seq) {
  if (password.empty() || password.size() > kMaxPasswordBytes) {
    SecureZeroString(&password);
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (has_pending_ || awaiting_reply_) {
    SecureZeroString(&password);
    return false;
  }
  pending_ = protocol::Unlock{};
  pending_.action = protocol::ControlAction::Unlock;
  pending_.seq = next_seq_++;
  pending_.password = std::move(password);
  SecureZeroString(&password);
  has_pending_ = true;
  awaiting_reply_ = false;
  send_started_ = false;
  pending_since_ms_ = 0;
  if (out_seq != nullptr) {
    *out_seq = pending_.seq;
  }
  return true;
}

bool UnlockClient::TakePending(protocol::Unlock* out, std::uint64_t now_ms) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!has_pending_) {
    return false;
  }
  has_pending_ = false;
  awaiting_reply_ = true;
  pending_seq_ = pending_.seq;
  if (!send_started_) {
    pending_since_ms_ = now_ms;
    send_started_ = true;
  }
  if (out != nullptr) {
    out->action = protocol::ControlAction::Unlock;
    out->seq = pending_.seq;
    out->password = std::move(pending_.password);
  }
  SecureZeroString(&pending_.password);
  return true;
}

void UnlockClient::MarkPending(protocol::Unlock&& request) {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_ = std::move(request);
  SecureZeroString(&request.password);
  pending_.action = protocol::ControlAction::Unlock;
  pending_.seq = pending_seq_;
  has_pending_ = true;
  awaiting_reply_ = false;
}

bool UnlockClient::OnAck(const protocol::UnlockAck& ack) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!awaiting_reply_ || ack.seq != pending_seq_) {
    return false;
  }
  awaiting_reply_ = false;
  has_pending_ = false;
  send_started_ = false;
  pending_since_ms_ = 0;
  SecureZeroString(&pending_.password);
  pending_ = protocol::Unlock{};
  state_.have_state = true;
  state_.ok = ack.ok;
  state_.seq = ack.seq;
  state_.message = ack.message;
  state_.error_code = ack.ok ? UnlockError::None : MapUnlockErrorCode(ack.error_code);
  state_.pending = false;
  return true;
}

bool UnlockClient::FailUnsupported(const std::string& message, protocol::UnlockAck* out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!awaiting_reply_) {
    return false;
  }
  awaiting_reply_ = false;
  has_pending_ = false;
  send_started_ = false;
  pending_since_ms_ = 0;
  SecureZeroString(&pending_.password);
  pending_ = protocol::Unlock{};
  state_.have_state = true;
  state_.ok = false;
  state_.error_code = UnlockError::Unsupported;
  state_.message = message;
  state_.seq = pending_seq_;
  state_.pending = false;
  if (out != nullptr) {
    out->action = protocol::ControlAction::Unlock;
    out->seq = pending_seq_;
    out->ok = false;
    out->error_code =
        std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported));
    out->message = message;
  }
  return true;
}

bool UnlockClient::ExpirePending(std::uint64_t now_ms) {
  std::lock_guard<std::mutex> lock(mutex_);
  if ((!awaiting_reply_ && !has_pending_) || !send_started_) {
    return false;
  }
  if (now_ms < pending_since_ms_ || now_ms - pending_since_ms_ < kTimeoutMs) {
    return false;
  }
  awaiting_reply_ = false;
  has_pending_ = false;
  send_started_ = false;
  pending_since_ms_ = 0;
  SecureZeroString(&pending_.password);
  pending_ = protocol::Unlock{};
  state_.pending = false;
  return true;
}

void UnlockClient::Reset() {
  std::lock_guard<std::mutex> lock(mutex_);
  SecureZeroString(&pending_.password);
  pending_ = protocol::Unlock{};
  has_pending_ = false;
  awaiting_reply_ = false;
  send_started_ = false;
  pending_seq_ = 0;
  next_seq_ = 1;
  pending_since_ms_ = 0;
  state_ = Snapshot{};
}

bool UnlockClient::HasAwaitingReply() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return awaiting_reply_;
}

UnlockClient::Snapshot UnlockClient::snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  Snapshot copy = state_;
  copy.pending = awaiting_reply_ || has_pending_;
  return copy;
}

}  // namespace session
}  // namespace nycdesk
