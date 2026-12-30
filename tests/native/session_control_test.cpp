// 隐私遮罩状态机（schema_rev 12）：开 / 关 / 会话结束自动撤销 / 排除失败降级。
//
// 为什么这一层值得单独一套用假后端的用例：**真后端在 MinGW 上编不了**（要 user32 的
// 置顶窗口），而这里要钉住的三件事全是纯逻辑：
//   1. 「要求开启」与「真的开着」必须能分开（失败时 active 不许为 true，
//      否则界面会显示一个本机根本不存在的状态）；
//   2. 遮罩一旦开着，会话结束（含异常退出路径）必须撤掉 —— 漏掉的代价是用户屏幕
//      上留一层擦不掉的黑窗；
//   3. 排除失败（WDA_EXCLUDEFROMCAPTURE 不可用）必须报降级，而不是报成功：
//      降级时远端也会黑，功能等于没用，这条位是整个功能里唯一能区分真假成功的地方。
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/session/input_block.hpp"
#include "nycdesk/session/lock_share_report.hpp"
#include "nycdesk/session/privacy_screen_content.hpp"
#include "nycdesk/session/session_control.hpp"

namespace {

using nycdesk::Status;
using nycdesk::session::LockScreenClient;
using nycdesk::session::PrivacyScreenClient;
using nycdesk::session::PrivacyScreenControl;
using nycdesk::session::PrivacyScreenOutcome;
using nycdesk::session::PrivacyScreenResult;
using nycdesk::session::SessionControlBackend;
using nycdesk::session::UnlockClient;
using nycdesk::session::UnlockError;
using nycdesk::session::UnlockServiceClient;

// 假后端：只记下「谁在什么时候被调了、参数是什么」，不做任何 OS 调用。
class FakeBackend final : public SessionControlBackend {
 public:
  Status LockScreen(std::uint32_t* os_error) override {
    ++lock_calls;
    if (os_error != nullptr) {
      *os_error = lock_error;
    }
    return lock_status;
  }

  Status SetPrivacyScreen(bool enabled, bool block_input, PrivacyScreenResult* result) override {
    ++privacy_calls;
    privacy_log.push_back(enabled);
    block_input_log.push_back(block_input);
    last_enabled = enabled;
    last_block_input = block_input;
    if (result != nullptr) {
      result->outcome = outcome;
      result->os_error = privacy_error;
      result->input_blocked = input_blocked_result && enabled && block_input;
    }
    return privacy_status;
  }

  int lock_calls{0};
  int privacy_calls{0};
  bool last_enabled{false};
  bool last_block_input{false};
  std::vector<bool> privacy_log;
  std::vector<bool> block_input_log;

  Status lock_status{Status::Ok};
  std::uint32_t lock_error{0};
  Status privacy_status{Status::Ok};
  PrivacyScreenOutcome outcome{PrivacyScreenOutcome::Applied};
  std::uint32_t privacy_error{0};
  // 模拟钩子装得上（默认）；置 false 模拟权限/策略导致装不上。
  bool input_blocked_result{true};
};

}  // namespace

TEST(session_control_privacy_enable_reports_applied) {
  FakeBackend backend;
  PrivacyScreenControl control(&backend);
  CHECK(!control.active());

  const PrivacyScreenControl::Update update = control.Set(true);
  CHECK(update.ok);
  CHECK(update.enabled);
  CHECK(update.capture_excluded);
  CHECK(update.outcome == PrivacyScreenOutcome::Applied);
  CHECK(control.active());
  CHECK(control.capture_excluded());
  CHECK_EQ(backend.privacy_calls, 1);
  CHECK(backend.last_enabled);
}

// 降级：遮罩上屏了，但没能从捕获里排除 —— 本机黑、远端也黑。
// 这一条必须是「开着但 capture_excluded=false」，两种错法都很贵：
//   * 报成功 → 主控端显示「隐私屏已开（远端正常）」，用户在远端看见一片黑，以为断线了；
//   * 报失败 → 会话结束时不撤遮罩（调用方以为没开过），用户屏幕留黑窗。
TEST(session_control_privacy_degraded_stays_active) {
  FakeBackend backend;
  backend.outcome = PrivacyScreenOutcome::Degraded;
  backend.privacy_error = 87;  // ERROR_INVALID_PARAMETER：WDA_EXCLUDEFROMCAPTURE 不可用时的典型值
  {
    PrivacyScreenControl control(&backend);
    const PrivacyScreenControl::Update update = control.Set(true);
    CHECK(update.ok);
    CHECK(update.enabled);
    CHECK(!update.capture_excluded);
    CHECK(update.outcome == PrivacyScreenOutcome::Degraded);
    CHECK(control.active());
    CHECK(!control.capture_excluded());
    CHECK_EQ(backend.privacy_error, 87U);
  }
  // 离开作用域 = 会话结束：降级态也必须被撤掉。
  CHECK_EQ(backend.privacy_calls, 2);
  CHECK(!backend.last_enabled);
}

TEST(session_control_privacy_failure_is_not_reported_as_on) {
  FakeBackend backend;
  backend.privacy_status = Status::Internal;
  backend.outcome = PrivacyScreenOutcome::Failed;
  backend.privacy_error = 5;
  {
    PrivacyScreenControl control(&backend);
    const PrivacyScreenControl::Update update = control.Set(true);
    CHECK(!update.ok);
    CHECK(!update.enabled);
    CHECK(!control.active());
  }
  // 没开成就不该在析构时再撤一次：那次调用只会把「失败」记成两条日志。
  CHECK_EQ(backend.privacy_calls, 1);
}

// 会话结束（Shutdown / 析构）是遮罩唯一的兜底出口，必须幂等且只在开着时动手。
TEST(session_control_shutdown_reverts_only_when_active) {
  FakeBackend backend;
  {
    PrivacyScreenControl control(&backend);
    control.Shutdown();  // 没开过：什么都不该发生
    CHECK_EQ(backend.privacy_calls, 0);
  }
  CHECK_EQ(backend.privacy_calls, 0);

  {
    PrivacyScreenControl control(&backend);
    CHECK(control.Set(true).ok);
    control.Shutdown();
    CHECK(!control.active());
    CHECK_EQ(backend.privacy_calls, 2);
    CHECK(!backend.last_enabled);
    control.Shutdown();  // 幂等：第二次不再调后端
    CHECK_EQ(backend.privacy_calls, 2);
  }
  // 析构时已经关掉了，不该再调一次。
  CHECK_EQ(backend.privacy_calls, 2);
}

TEST(session_control_privacy_toggle_is_idempotent) {
  FakeBackend backend;
  PrivacyScreenControl control(&backend);
  CHECK(control.Set(true).ok);
  CHECK(control.Set(true).ok);
  CHECK(control.active());
  // 两次开启都必须真的下到后端（幂等由后端保证「不叠第二个窗口」），
  // 但状态机自己不许因为重复调用而漂移。
  CHECK_EQ(backend.privacy_calls, 2);
  CHECK(control.active());

  CHECK(control.Set(false).ok);
  CHECK(!control.active());
  CHECK(!control.capture_excluded());
  CHECK_EQ(backend.privacy_calls, 3);
  CHECK(!backend.last_enabled);
}

// 没有后端 = 本端没有这条能力：开启必须失败，不能假装成功；关闭视为已经关着。
TEST(session_control_without_backend_never_claims_success) {
  PrivacyScreenControl control(nullptr);
  const PrivacyScreenControl::Update on = control.Set(true);
  CHECK(!on.ok);
  CHECK(!on.enabled);
  CHECK(on.outcome == PrivacyScreenOutcome::Unsupported);
  CHECK(!control.active());

  const PrivacyScreenControl::Update off = control.Set(false);
  CHECK(off.ok);
  CHECK(!off.enabled);
  CHECK(!control.active());
}

// 主控端隐私屏请求通道（v1.32）：请求 → ack 状态机。
//
// 判据与宿主侧互补：这里守的是「界面不做乐观置位」与「降级/失败/迟到 ack 各自处置」。
TEST(privacy_client_request_is_not_optimistic) {
  PrivacyScreenClient client;
  CHECK(!client.snapshot().have_state);
  CHECK(!client.HasAwaitingReply());

  client.Request(true);
  nycdesk::protocol::PrivacyScreen request{};
  CHECK(client.TakePending(&request));
  CHECK(request.action == nycdesk::protocol::ControlAction::PrivacyScreen);
  CHECK_EQ(request.seq, std::uint32_t{1});
  CHECK(request.enabled);
  CHECK(client.HasAwaitingReply());
  // ★ 请求发出、ack 未到：状态仍是「还没收到过」，不许乐观显示已开启。
  CHECK(!client.snapshot().have_state);
  CHECK(!client.snapshot().enabled);
  CHECK(client.snapshot().pending);

  nycdesk::protocol::PrivacyScreenAck ack{};
  ack.action = nycdesk::protocol::ControlAction::PrivacyScreen;
  ack.seq = 1;
  ack.ok = true;
  ack.enabled = true;
  ack.capture_excluded = true;
  client.OnAck(ack);
  const PrivacyScreenClient::Snapshot on = client.snapshot();
  CHECK(on.have_state);
  CHECK(on.ok);
  CHECK(on.enabled);
  CHECK(on.capture_excluded);
  CHECK(!on.pending);
  CHECK(!client.HasAwaitingReply());
}

// 降级：遮罩在（enabled=true）但没从捕获排除（capture_excluded=false）—— 远端也会黑。
// 这两个位必须原样保留，折叠成「成功」或「失败」都会让界面说错话。
TEST(privacy_client_degraded_keeps_capture_excluded_false) {
  PrivacyScreenClient client;
  client.Request(true);
  nycdesk::protocol::PrivacyScreen request{};
  CHECK(client.TakePending(&request));

  nycdesk::protocol::PrivacyScreenAck ack{};
  ack.seq = request.seq;
  ack.ok = true;
  ack.enabled = true;
  ack.capture_excluded = false;
  client.OnAck(ack);
  const PrivacyScreenClient::Snapshot snapshot = client.snapshot();
  CHECK(snapshot.have_state);
  CHECK(snapshot.ok);
  CHECK(snapshot.enabled);
  CHECK(!snapshot.capture_excluded);
}

// 失败时保持原状态：界面显示的必须是远端实际状态，不是我们想要的。
TEST(privacy_client_failure_keeps_previous_state) {
  PrivacyScreenClient client;
  client.Request(true);
  nycdesk::protocol::PrivacyScreen request{};
  CHECK(client.TakePending(&request));
  nycdesk::protocol::PrivacyScreenAck on{};
  on.seq = request.seq;
  on.ok = true;
  on.enabled = true;
  on.capture_excluded = true;
  client.OnAck(on);

  client.Request(false);
  CHECK(client.TakePending(&request));
  CHECK(!request.enabled);
  nycdesk::protocol::PrivacyScreenAck failed{};
  failed.seq = request.seq;
  failed.ok = false;
  failed.enabled = false;
  failed.error_code = "INTERNAL";
  failed.message = "privacy screen could not be applied";
  client.OnAck(failed);
  const PrivacyScreenClient::Snapshot snapshot = client.snapshot();
  CHECK(snapshot.have_state);
  CHECK(!snapshot.ok);
  CHECK(snapshot.enabled);  // 失败时仍显示远端实际还开着
  CHECK(snapshot.capture_excluded);
  CHECK_EQ(snapshot.error_code, std::string("INTERNAL"));
  CHECK_EQ(snapshot.message, std::string("privacy screen could not be applied"));
}

// 迟到的旧 ack（seq 对不上在途请求）不许覆盖当前状态。
TEST(privacy_client_late_ack_with_stale_seq_is_ignored) {
  PrivacyScreenClient client;
  client.Request(true);
  nycdesk::protocol::PrivacyScreen first{};
  CHECK(client.TakePending(&first));
  client.Request(false);
  nycdesk::protocol::PrivacyScreen second{};
  CHECK(client.TakePending(&second));
  CHECK_EQ(second.seq, first.seq + 1);

  nycdesk::protocol::PrivacyScreenAck stale{};
  stale.seq = first.seq;
  stale.ok = true;
  stale.enabled = true;
  stale.capture_excluded = true;
  client.OnAck(stale);
  CHECK(!client.snapshot().have_state);
  CHECK(client.HasAwaitingReply());

  nycdesk::protocol::PrivacyScreenAck fresh{};
  fresh.seq = second.seq;
  fresh.ok = true;
  fresh.enabled = false;
  client.OnAck(fresh);
  CHECK(client.snapshot().have_state);
  CHECK(!client.snapshot().enabled);
}

// 老被控端回的 VERSION_UNSUPPORTED / CAPABILITY_UNSUPPORTED 翻成本功能的失败结论：
// 没有它界面要等满 3s 超时才显示「远端没有响应」，而真实原因是「远端版本不支持」。
TEST(privacy_client_unsupported_error_fails_awaiting_request) {
  PrivacyScreenClient client;
  CHECK(!client.FailUnsupported("x", nullptr));
  client.Request(true);
  nycdesk::protocol::PrivacyScreen request{};
  CHECK(client.TakePending(&request));

  nycdesk::protocol::PrivacyScreenAck rejected{};
  CHECK(client.FailUnsupported("被控端这一版不支持隐私屏", &rejected));
  CHECK(!rejected.ok);
  CHECK_EQ(rejected.seq, request.seq);
  CHECK_EQ(rejected.error_code, std::string("CAPABILITY_UNSUPPORTED"));
  CHECK_EQ(rejected.message, std::string("被控端这一版不支持隐私屏"));
  const PrivacyScreenClient::Snapshot snapshot = client.snapshot();
  CHECK(snapshot.have_state);
  CHECK(!snapshot.ok);
  CHECK(!snapshot.enabled);
  CHECK_EQ(snapshot.error_code, std::string("CAPABILITY_UNSUPPORTED"));
  CHECK(!client.HasAwaitingReply());
  // 已经不在等回包：第二条错误不许再抢这个结论。
  CHECK(!client.FailUnsupported("again", nullptr));
}

// 发送失败挂回去：下一拍重发并分配新 seq；挂回去期间不算「在等回包」。
TEST(privacy_client_mark_pending_retries_with_new_seq) {
  PrivacyScreenClient client;
  client.Request(true);
  nycdesk::protocol::PrivacyScreen first{};
  CHECK(client.TakePending(&first));
  client.MarkPending();
  CHECK(!client.HasAwaitingReply());
  CHECK(client.snapshot().pending);

  nycdesk::protocol::PrivacyScreen second{};
  CHECK(client.TakePending(&second));
  CHECK_EQ(second.seq, first.seq + 1);
  CHECK(second.enabled);
  CHECK(client.HasAwaitingReply());
}

// 主控端锁屏请求通道（v1.34）：请求 → ack 状态机。
//
// 判据与隐私屏互补：锁屏是单程动作，成功之后 locked 置 true 且不再接受第二次请求；
// 失败保持未锁状态并带出 LockWorkStation 的 OS 错误码（排查方向只有它给得出来）。
TEST(lock_screen_client_request_is_not_optimistic) {
  LockScreenClient client;
  CHECK(!client.snapshot().have_state);
  CHECK(!client.HasAwaitingReply());

  CHECK(client.Request());
  nycdesk::protocol::LockScreen request{};
  CHECK(client.TakePending(&request));
  CHECK(request.action == nycdesk::protocol::ControlAction::LockScreen);
  CHECK_EQ(request.seq, std::uint32_t{1});
  CHECK(client.HasAwaitingReply());
  // ★ 请求发出、ack 未到：不许乐观显示已锁屏。
  CHECK(!client.snapshot().have_state);
  CHECK(!client.snapshot().locked);
  CHECK(client.snapshot().pending);

  nycdesk::protocol::LockScreenAck ack{};
  ack.action = nycdesk::protocol::ControlAction::LockScreen;
  ack.seq = 1;
  ack.ok = true;
  client.OnAck(ack);
  const LockScreenClient::Snapshot locked = client.snapshot();
  CHECK(locked.have_state);
  CHECK(locked.ok);
  CHECK(locked.locked);
  CHECK(!locked.pending);
  CHECK(!client.HasAwaitingReply());
  // 已经锁上：再点一次不许再发（单程动作，重复请求只会产生第二条 ack）。
  CHECK(!client.Request());
}

TEST(lock_screen_client_failure_keeps_unlocked_and_carries_os_error) {
  LockScreenClient client;
  CHECK(client.Request());
  nycdesk::protocol::LockScreen request{};
  CHECK(client.TakePending(&request));

  nycdesk::protocol::LockScreenAck failed{};
  failed.action = nycdesk::protocol::ControlAction::LockScreen;
  failed.seq = request.seq;
  failed.ok = false;
  failed.lock_error = 5;  // ERROR_ACCESS_DENIED
  failed.error_code = "INTERNAL";
  failed.message = "LockWorkStation failed on this host";
  client.OnAck(failed);
  const LockScreenClient::Snapshot snapshot = client.snapshot();
  CHECK(snapshot.have_state);
  CHECK(!snapshot.ok);
  CHECK(!snapshot.locked);
  CHECK_EQ(snapshot.lock_error, std::uint32_t{5});
  CHECK_EQ(snapshot.error_code, std::string("INTERNAL"));
  CHECK_EQ(snapshot.message, std::string("LockWorkStation failed on this host"));
  // 失败后可以再试一次（与「已锁屏」不同）。
  CHECK(client.Request());
}

TEST(lock_screen_client_late_ack_with_stale_seq_is_ignored) {
  LockScreenClient client;
  CHECK(client.Request());
  nycdesk::protocol::LockScreen request{};
  CHECK(client.TakePending(&request));

  nycdesk::protocol::LockScreenAck stale{};
  stale.seq = request.seq + 99;
  stale.ok = true;
  client.OnAck(stale);
  CHECK(!client.snapshot().have_state);
  CHECK(!client.snapshot().locked);
  CHECK(client.HasAwaitingReply());

  nycdesk::protocol::LockScreenAck fresh{};
  fresh.seq = request.seq;
  fresh.ok = true;
  client.OnAck(fresh);
  CHECK(client.snapshot().have_state);
  CHECK(client.snapshot().locked);
}

TEST(lock_screen_client_unsupported_error_fails_awaiting_request) {
  LockScreenClient client;
  CHECK(!client.FailUnsupported("x", nullptr));
  CHECK(client.Request());
  nycdesk::protocol::LockScreen request{};
  CHECK(client.TakePending(&request));

  nycdesk::protocol::LockScreenAck rejected{};
  CHECK(client.FailUnsupported("被控端这一版不支持锁屏", &rejected));
  CHECK(!rejected.ok);
  CHECK_EQ(rejected.seq, request.seq);
  CHECK_EQ(rejected.error_code, std::string("CAPABILITY_UNSUPPORTED"));
  CHECK_EQ(rejected.message, std::string("被控端这一版不支持锁屏"));
  const LockScreenClient::Snapshot snapshot = client.snapshot();
  CHECK(snapshot.have_state);
  CHECK(!snapshot.ok);
  CHECK(!snapshot.locked);
  CHECK(!client.HasAwaitingReply());
  // 已经不在等回包：第二条错误不许再抢这个结论。
  CHECK(!client.FailUnsupported("again", nullptr));
}

TEST(lock_screen_client_mark_pending_retries_with_new_seq) {
  LockScreenClient client;
  CHECK(client.Request());
  nycdesk::protocol::LockScreen first{};
  CHECK(client.TakePending(&first));
  client.MarkPending();
  CHECK(!client.HasAwaitingReply());
  CHECK(client.snapshot().pending);

  nycdesk::protocol::LockScreen second{};
  CHECK(client.TakePending(&second));
  CHECK_EQ(second.seq, first.seq + 1);
  CHECK(client.HasAwaitingReply());
}

// lock_state 的 seq 只在宿主实例内单调（宿主重启归零）：按「不重复」去重，不能按「更大」判。
// 按「更大」判会把新实例的第一条状态丢掉（NYCD-322 实测：重启宿主后画面锁着、按钮写可控制）。
TEST(lock_screen_client_lock_state_dedupes_by_non_repeat_seq) {
  LockScreenClient client;
  nycdesk::protocol::LockState locked{};
  locked.action = nycdesk::protocol::ControlAction::LockState;
  locked.seq = 1;
  locked.state = nycdesk::protocol::SessionLockState::Locked;
  CHECK(client.OnLockState(locked));
  CHECK(client.snapshot().have_lock_state);
  CHECK(client.snapshot().locked);
  CHECK_EQ(client.snapshot().lock_state_seq, std::uint32_t{1});

  // 同一个 seq 的重传丢弃；同值不同 seq 也不改状态。
  CHECK(!client.OnLockState(locked));
  nycdesk::protocol::LockState repeat{};
  repeat.action = nycdesk::protocol::ControlAction::LockState;
  repeat.seq = 2;
  repeat.state = nycdesk::protocol::SessionLockState::Locked;
  CHECK(!client.OnLockState(repeat));

  nycdesk::protocol::LockState unlocked{};
  unlocked.action = nycdesk::protocol::ControlAction::LockState;
  unlocked.seq = 3;
  unlocked.state = nycdesk::protocol::SessionLockState::Unlocked;
  CHECK(client.OnLockState(unlocked));
  CHECK(!client.snapshot().locked);

  // 宿主重启把 seq 打回 1：这是新实例的第一条状态，必须接受。
  nycdesk::protocol::LockState restarted{};
  restarted.action = nycdesk::protocol::ControlAction::LockState;
  restarted.seq = 1;
  restarted.state = nycdesk::protocol::SessionLockState::Locked;
  CHECK(client.OnLockState(restarted));
  CHECK(client.snapshot().locked);
  // 同一个 seq 的重传仍然丢弃。
  nycdesk::protocol::LockState duplicate{};
  duplicate.action = nycdesk::protocol::ControlAction::LockState;
  duplicate.seq = 1;
  duplicate.state = nycdesk::protocol::SessionLockState::Unlocked;
  CHECK(!client.OnLockState(duplicate));
  CHECK(client.snapshot().locked);
}

// lock_share_state：失败原因必须原样保留（服务未装/忙/过旧/本地失败），旧 seq 丢弃。
TEST(lock_screen_client_lock_share_state_dedupes_and_keeps_reason) {
  LockScreenClient client;
  nycdesk::protocol::LockShareState failed{};
  failed.action = nycdesk::protocol::ControlAction::LockShareState;
  failed.seq = 1;
  failed.state = nycdesk::protocol::LockSharePhase::Failed;
  failed.reason = nycdesk::protocol::LockShareReason::ServiceUnavailable;
  failed.message = "service not installed";
  CHECK(client.OnLockShareState(failed));
  LockScreenClient::Snapshot snapshot = client.snapshot();
  CHECK(snapshot.lock_share_state == nycdesk::protocol::LockSharePhase::Failed);
  CHECK(snapshot.lock_share_reason == nycdesk::protocol::LockShareReason::ServiceUnavailable);
  CHECK_EQ(snapshot.lock_share_seq, std::uint32_t{1});
  CHECK_EQ(snapshot.lock_share_message, std::string("service not installed"));

  nycdesk::protocol::LockShareState sharing{};
  sharing.action = nycdesk::protocol::ControlAction::LockShareState;
  sharing.seq = 2;
  sharing.state = nycdesk::protocol::LockSharePhase::Sharing;
  sharing.reason = nycdesk::protocol::LockShareReason::Ok;
  CHECK(client.OnLockShareState(sharing));
  snapshot = client.snapshot();
  CHECK(snapshot.lock_share_state == nycdesk::protocol::LockSharePhase::Sharing);
  CHECK(snapshot.lock_share_reason == nycdesk::protocol::LockShareReason::Ok);

  // 迟到的旧状态（seq 更小）不能把「已恢复」覆盖回失败。
  nycdesk::protocol::LockShareState stale{};
  stale.action = nycdesk::protocol::ControlAction::LockShareState;
  stale.seq = 1;
  stale.state = nycdesk::protocol::LockSharePhase::Failed;
  stale.reason = nycdesk::protocol::LockShareReason::ServiceBusy;
  CHECK(!client.OnLockShareState(stale));
  CHECK(client.snapshot().lock_share_state == nycdesk::protocol::LockSharePhase::Sharing);

  nycdesk::protocol::LockShareState stopped{};
  stopped.action = nycdesk::protocol::ControlAction::LockShareState;
  stopped.seq = 3;
  stopped.state = nycdesk::protocol::LockSharePhase::Stopped;
  stopped.reason = nycdesk::protocol::LockShareReason::Ok;
  CHECK(client.OnLockShareState(stopped));
  CHECK(client.snapshot().lock_share_state == nycdesk::protocol::LockSharePhase::Stopped);
}

// schema_rev 38：本地键鼠过滤判定（纯函数）。注入事件放行、本地物理输入吞掉 ——
// 写反的表现是远程控制完全失灵或本地键鼠完全锁死，两种都只能在真机上撞到。
TEST(input_block_filter_swallows_physical_and_passes_injected) {
  using nycdesk::session::IsInjectedInputFlags;
  using nycdesk::session::ShouldSwallowLocalInput;
  CHECK(ShouldSwallowLocalInput(false));  // 本地物理输入：吞掉
  CHECK(!ShouldSwallowLocalInput(true));  // 远程注入：放行
  // 键盘：LLKHF_INJECTED=0x10 / LLKHF_LOWER_IL_INJECTED=0x02
  CHECK(IsInjectedInputFlags(0x10, 0x10 | 0x02));
  CHECK(IsInjectedInputFlags(0x02, 0x10 | 0x02));
  CHECK(!IsInjectedInputFlags(0x00, 0x10 | 0x02));
  // 鼠标：LLMHF_INJECTED=0x01 / LLMHF_LOWER_IL_INJECTED=0x02
  CHECK(IsInjectedInputFlags(0x01, 0x01 | 0x02));
  CHECK(!IsInjectedInputFlags(0x00, 0x01 | 0x02));
}

// schema_rev 38：block_input 状态机转换（开/关/只撤钩子/钩子装不上）。
TEST(session_control_privacy_block_input_state_machine) {
  FakeBackend backend;
  PrivacyScreenControl control(&backend);
  // enabled=true + block_input=true → 遮罩 + 钩子
  const PrivacyScreenControl::Update on = control.Set(true, true);
  CHECK(on.ok);
  CHECK(on.enabled);
  CHECK(on.block_input);
  CHECK(on.input_blocked);
  CHECK(control.active());
  CHECK(control.input_blocked());
  CHECK(backend.last_enabled);
  CHECK(backend.last_block_input);

  // enabled=true + block_input=false → 只撤钩子，遮罩保留
  const PrivacyScreenControl::Update unblocked = control.Set(true, false);
  CHECK(unblocked.ok);
  CHECK(unblocked.enabled);
  CHECK(!unblocked.block_input);
  CHECK(!unblocked.input_blocked);
  CHECK(control.active());
  CHECK(!control.input_blocked());
  CHECK(backend.last_enabled);
  CHECK(!backend.last_block_input);

  // 再开钩子，然后 enabled=false（即使请求里还带 block_input=true）→ 两者一起撤
  CHECK(control.Set(true, true).input_blocked);
  const PrivacyScreenControl::Update off = control.Set(false, true);
  CHECK(off.ok);
  CHECK(!off.enabled);
  CHECK(!off.input_blocked);
  CHECK(!control.active());
  CHECK(!control.input_blocked());
  CHECK(!backend.last_enabled);
  CHECK(!backend.last_block_input);
}

// 钩子装不上：遮罩照常 Applied，但 input_blocked 必须如实为 false（不能回显请求）。
TEST(session_control_privacy_block_input_hook_failure_is_reported) {
  FakeBackend backend;
  backend.input_blocked_result = false;
  PrivacyScreenControl control(&backend);
  const PrivacyScreenControl::Update update = control.Set(true, true);
  CHECK(update.ok);
  CHECK(update.enabled);
  CHECK(update.block_input);
  CHECK(!update.input_blocked);
  CHECK(control.active());
  CHECK(!control.input_blocked());
}

// RAII：会话结束（析构）时钩子与遮罩一起撤掉。
TEST(session_control_privacy_block_input_reverted_on_destroy) {
  FakeBackend backend;
  {
    PrivacyScreenControl control(&backend);
    CHECK(control.Set(true, true).input_blocked);
    CHECK_EQ(backend.privacy_calls, 1);
  }
  CHECK_EQ(backend.privacy_calls, 2);
  CHECK(!backend.last_enabled);
  CHECK(!backend.last_block_input);
}

// ack 的 input_blocked：请求带 block_input、回包带实际状态；失败保持原状态。
TEST(privacy_client_block_input_request_and_ack) {
  PrivacyScreenClient client;
  client.Request(true, true);
  nycdesk::protocol::PrivacyScreen request{};
  CHECK(client.TakePending(&request));
  CHECK(request.block_input);

  nycdesk::protocol::PrivacyScreenAck ack{};
  ack.seq = request.seq;
  ack.ok = true;
  ack.enabled = true;
  ack.capture_excluded = true;
  ack.input_blocked = true;
  client.OnAck(ack);
  CHECK(client.snapshot().input_blocked);

  // 失败时保持原状态（仍显示远端实际还禁着键鼠）。
  client.Request(false, false);
  CHECK(client.TakePending(&request));
  CHECK(!request.block_input);
  nycdesk::protocol::PrivacyScreenAck failed{};
  failed.seq = request.seq;
  failed.ok = false;
  client.OnAck(failed);
  CHECK(client.snapshot().input_blocked);

  // 老被控端不支持：FailUnsupported 也带出实际状态。
  client.Request(true, true);
  CHECK(client.TakePending(&request));
  nycdesk::protocol::PrivacyScreenAck rejected{};
  CHECK(client.FailUnsupported("x", &rejected));
  CHECK(rejected.input_blocked);
}

// schema_rev 38：自定义隐私画面的内容选择与居中按比例缩放矩形（纯逻辑）。
TEST(privacy_screen_content_mode_and_fit_rect) {
  using nycdesk::session::FallbackPrivacyScreenContentMode;
  using nycdesk::session::FitPrivacyImageRect;
  using nycdesk::session::PrivacyImageRect;
  using nycdesk::session::PrivacyScreenContent;
  using nycdesk::session::PrivacyScreenContentMode;
  using nycdesk::session::SelectPrivacyScreenContentMode;

  PrivacyScreenContent content;
  CHECK(SelectPrivacyScreenContentMode(content) == PrivacyScreenContentMode::Default);
  content.text = "hello";
  CHECK(SelectPrivacyScreenContentMode(content) == PrivacyScreenContentMode::Text);
  content.image_path = "C:/x.png";
  CHECK(SelectPrivacyScreenContentMode(content) == PrivacyScreenContentMode::Image);
  CHECK(FallbackPrivacyScreenContentMode() == PrivacyScreenContentMode::Default);

  // 16:9 图片放进 1920x1080：满屏居中。
  PrivacyImageRect rect = FitPrivacyImageRect(1920, 1080, 1920, 1080);
  CHECK_EQ(rect.x, 0);
  CHECK_EQ(rect.y, 0);
  CHECK_EQ(rect.width, 1920u);
  CHECK_EQ(rect.height, 1080u);
  // 100x50 放进 1000x1000：宽度受限，上下居中。
  rect = FitPrivacyImageRect(100, 50, 1000, 1000);
  CHECK_EQ(rect.width, 1000u);
  CHECK_EQ(rect.height, 500u);
  CHECK_EQ(rect.x, 0);
  CHECK_EQ(rect.y, 250);
  // 50x100 放进 1000x1000：高度受限，左右居中。
  rect = FitPrivacyImageRect(50, 100, 1000, 1000);
  CHECK_EQ(rect.width, 500u);
  CHECK_EQ(rect.height, 1000u);
  CHECK_EQ(rect.x, 250);
  CHECK_EQ(rect.y, 0);
  // 零尺寸：返回全 0（调用方据此跳过绘制）。
  rect = FitPrivacyImageRect(0, 100, 1000, 1000);
  CHECK_EQ(rect.width, 0u);
  CHECK_EQ(rect.height, 0u);
}

// NYCD-474 F5：生产 PaintOverlay 必须真的调上面这两个 helper，而不是自己内联重写判断。
// 为什么读源码：PaintOverlay 是 win_media 的 Win32 绘制路径，MinGW 公共单测链不到它；
// 像素行为由 session_control_win_test 覆盖，这条只钉「单测与平台层共用同一条口径」。
TEST(privacy_screen_paint_overlay_uses_shared_content_helpers) {
  const std::string path =
      std::string(NYCDESK_REPO_ROOT) + "/native/win_media/session_control_win.cpp";
  std::ifstream source(path, std::ios::binary);
  CHECK(source.is_open());
  const std::string text((std::istreambuf_iterator<char>(source)),
                         std::istreambuf_iterator<char>());
  const std::size_t begin = text.find("void PaintOverlay(");
  CHECK(begin != std::string::npos);
  const std::size_t end = text.find("\n}", begin);
  CHECK(end != std::string::npos);
  const std::string body = text.substr(begin, end - begin);
  CHECK(body.find("SelectPrivacyScreenContentMode") != std::string::npos);
  CHECK(body.find("FallbackPrivacyScreenContentMode") != std::string::npos);
}

// 锁屏共享失败分类 → 线上原因码（schema_rev 32 的 LockShareReason）。
//
// 为什么值得一条用例：四个分类对应主控端用户四个不同的动作（装服务 / 等一下 / 重装 /
// 看被控端日志）。映射串一位，用户就会拿着「服务忙」的文案去重装服务，而这类错误
// 只在真锁屏时才走到 —— 没有这条纯函数用例，只能靠真机黑屏去发现。
TEST(session_control_lock_share_reason_mapping_is_one_to_one) {
  using nycdesk::protocol::LockShareReason;
  using nycdesk::session::LockShareFailureName;
  using nycdesk::session::LockShareFailure;
  using nycdesk::session::LockShareReasonFor;

  CHECK(LockShareReasonFor(LockShareFailure::None) == LockShareReason::Ok);
  CHECK(LockShareReasonFor(LockShareFailure::ServiceUnavailable) ==
        LockShareReason::ServiceUnavailable);
  CHECK(LockShareReasonFor(LockShareFailure::ServiceBusy) == LockShareReason::ServiceBusy);
  CHECK(LockShareReasonFor(LockShareFailure::ServiceTooOld) == LockShareReason::ServiceTooOld);
  CHECK(LockShareReasonFor(LockShareFailure::Local) == LockShareReason::Local);

  // 双射的两个方向都查：两个分类落到同一个 wire 值 = 主控端丢掉一半的信息；
  // Next 一个分类落到同一值 = 界面把 A 的动作用在 B 上。
  const LockShareFailure failures[] = {LockShareFailure::None,
                                       LockShareFailure::ServiceUnavailable,
                                       LockShareFailure::ServiceBusy,
                                       LockShareFailure::ServiceTooOld, LockShareFailure::Local};
  for (std::size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
    for (std::size_t j = i + 1; j < sizeof(failures) / sizeof(failures[0]); ++j) {
      CHECK(LockShareReasonFor(failures[i]) != LockShareReasonFor(failures[j]));
    }
  }

  // 日志名同样必须各自成型（`lock_screen share=unavailable failure=` 那一行靠它分流）。
  for (std::size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
    for (std::size_t j = i + 1; j < sizeof(failures) / sizeof(failures[0]); ++j) {
      CHECK(std::string(LockShareFailureName(failures[i])) !=
            std::string(LockShareFailureName(failures[j])));
    }
  }
}

// 主控端解锁服务通道（v1.35 / schema_rev 14）：get/set 共用一条回包，回包是 SCM 真值。
//
// 判据守的是三件产品事实：
//   1. 请求发出后**不做乐观置位**：running/available 只能等回包；
//   2. set 失败时回包仍是 SCM 真值（错误码只标 SET_FAILED，状态照回包）；
//   3. 迟到的旧 seq 不覆盖当前状态；老被控端不支持时把在途请求翻成失败结论。
TEST(unlock_service_client_get_is_not_optimistic) {
  UnlockServiceClient client;
  CHECK(!client.snapshot().have_state);
  CHECK(!client.HasAwaitingReply());

  CHECK(client.RequestGet());
  // 在途时不许再登记第二条请求。
  CHECK(!client.RequestGet());
  CHECK(!client.RequestSet(true));
  CHECK(client.snapshot().pending);
  CHECK(!client.snapshot().have_state);

  nycdesk::protocol::UnlockServiceGet request{};
  nycdesk::protocol::UnlockServiceSet unused_set{};
  bool is_set = true;
  CHECK(client.TakePending(&request, &unused_set, &is_set));
  CHECK(!is_set);
  CHECK(request.action == nycdesk::protocol::ControlAction::UnlockServiceGet);
  CHECK_EQ(request.seq, std::uint32_t{1});
  CHECK(client.HasAwaitingReply());

  nycdesk::protocol::UnlockServiceState reply{};
  reply.action = nycdesk::protocol::ControlAction::UnlockServiceState;
  reply.seq = 1;
  reply.running = true;
  reply.available = true;
  reply.reason = "远程解锁服务正在运行";
  client.OnState(reply);
  const UnlockServiceClient::Snapshot snapshot = client.snapshot();
  CHECK(snapshot.have_state);
  CHECK(snapshot.running);
  CHECK(snapshot.available);
  CHECK_EQ(snapshot.seq, std::uint32_t{1});
  CHECK(!snapshot.pending);
  CHECK(snapshot.error_code.empty());
  CHECK_EQ(snapshot.message, std::string("远程解锁服务正在运行"));
  CHECK(!client.HasAwaitingReply());
}

// 服务在跑但无交互会话：running 与 available 必须分开保留（下一步动作不同）。
TEST(unlock_service_client_keeps_running_and_available_separate) {
  UnlockServiceClient client;
  CHECK(client.RequestGet());
  nycdesk::protocol::UnlockServiceGet request{};
  nycdesk::protocol::UnlockServiceSet set_request{};
  bool is_set = true;
  CHECK(client.TakePending(&request, &set_request, &is_set));

  nycdesk::protocol::UnlockServiceState reply{};
  reply.seq = request.seq;
  reply.running = true;
  reply.available = false;
  reply.reason = "远程解锁服务在运行，但当前没有交互会话（无人登录）";
  client.OnState(reply);
  const UnlockServiceClient::Snapshot snapshot = client.snapshot();
  CHECK(snapshot.running);
  CHECK(!snapshot.available);
  CHECK(snapshot.error_code.empty());
}

// set 失败（权限不足）：回包仍是 SCM 真值，error_code 标 SET_FAILED，running 不乐观置位。
TEST(unlock_service_client_set_failure_keeps_scm_truth) {
  UnlockServiceClient client;
  CHECK(client.RequestSet(true));
  nycdesk::protocol::UnlockServiceGet get_request{};
  nycdesk::protocol::UnlockServiceSet set_request{};
  bool is_set = false;
  CHECK(client.TakePending(&get_request, &set_request, &is_set));
  CHECK(is_set);
  CHECK(set_request.action == nycdesk::protocol::ControlAction::UnlockServiceSet);
  CHECK_EQ(set_request.seq, std::uint32_t{1});
  CHECK(set_request.enabled);

  nycdesk::protocol::UnlockServiceState reply{};
  reply.seq = set_request.seq;
  reply.running = false;
  reply.available = false;
  reply.reason = "需要管理员权限才能启动（安装时未授予该账户权限）";
  client.OnState(reply);
  const UnlockServiceClient::Snapshot snapshot = client.snapshot();
  CHECK(snapshot.have_state);
  CHECK(!snapshot.running);
  CHECK(!snapshot.available);
  CHECK_EQ(snapshot.error_code, std::string("SET_FAILED"));
  CHECK_EQ(snapshot.message, reply.reason);

  // set 达到目标状态：error_code 清空。
  CHECK(client.RequestSet(false));
  CHECK(client.TakePending(&get_request, &set_request, &is_set));
  CHECK(is_set);
  CHECK(!set_request.enabled);
  nycdesk::protocol::UnlockServiceState stopped{};
  stopped.seq = set_request.seq;
  stopped.running = false;
  stopped.available = false;
  stopped.reason = "远程解锁服务已经停止";
  client.OnState(stopped);
  CHECK(client.snapshot().error_code.empty());
  CHECK_EQ(client.snapshot().seq, set_request.seq);
}

// 迟到的旧 seq 不覆盖当前状态，也不清掉在途标记。
TEST(unlock_service_client_ignores_stale_seq) {
  UnlockServiceClient client;
  CHECK(client.RequestGet());
  nycdesk::protocol::UnlockServiceGet get_request{};
  nycdesk::protocol::UnlockServiceSet set_request{};
  bool is_set = true;
  CHECK(client.TakePending(&get_request, &set_request, &is_set));

  nycdesk::protocol::UnlockServiceState stale{};
  stale.seq = get_request.seq + 5;
  stale.running = true;
  stale.available = true;
  stale.reason = "stale";
  client.OnState(stale);
  CHECK(!client.snapshot().have_state);
  CHECK(client.HasAwaitingReply());

  nycdesk::protocol::UnlockServiceState fresh{};
  fresh.seq = get_request.seq;
  fresh.running = false;
  fresh.available = false;
  fresh.reason = "远程解锁服务已停止";
  client.OnState(fresh);
  CHECK(client.snapshot().have_state);
  CHECK(!client.snapshot().running);

  // 当前没有在途请求时，再多来一条同 seq 的重复回包也不能改状态。
  nycdesk::protocol::UnlockServiceState duplicate = fresh;
  duplicate.running = true;
  duplicate.available = true;
  client.OnState(duplicate);
  CHECK(!client.snapshot().running);
}

// 老被控端回的 VERSION_UNSUPPORTED / CAPABILITY_UNSUPPORTED：翻成 UNSUPPORTED 失败结论。
TEST(unlock_service_client_unsupported_fails_awaiting_request) {
  UnlockServiceClient client;
  nycdesk::protocol::UnlockServiceState rejected{};
  CHECK(!client.FailUnsupported("not supported", &rejected));

  CHECK(client.RequestSet(true));
  nycdesk::protocol::UnlockServiceGet get_request{};
  nycdesk::protocol::UnlockServiceSet set_request{};
  bool is_set = false;
  CHECK(client.TakePending(&get_request, &set_request, &is_set));
  CHECK(is_set);
  CHECK(client.FailUnsupported("peer too old", &rejected));
  CHECK(rejected.action == nycdesk::protocol::ControlAction::UnlockServiceState);
  CHECK_EQ(rejected.seq, set_request.seq);
  CHECK_EQ(rejected.reason, std::string("peer too old"));
  const UnlockServiceClient::Snapshot snapshot = client.snapshot();
  CHECK(snapshot.have_state);
  CHECK_EQ(snapshot.error_code, std::string("CAPABILITY_UNSUPPORTED"));
  CHECK_EQ(snapshot.message, std::string("peer too old"));
  CHECK(!snapshot.pending);
  CHECK(!client.HasAwaitingReply());
  CHECK(!client.FailUnsupported("second", &rejected));
}

// 发送失败挂回去：重试分配新 seq，旧的在途回包不再被接受。
TEST(unlock_service_client_mark_pending_retries_with_new_seq) {
  UnlockServiceClient client;
  CHECK(client.RequestGet());
  nycdesk::protocol::UnlockServiceGet first_get{};
  nycdesk::protocol::UnlockServiceSet first_set{};
  bool is_set = true;
  CHECK(client.TakePending(&first_get, &first_set, &is_set));
  CHECK_EQ(first_get.seq, std::uint32_t{1});
  client.MarkPending();
  // 没发出去就不算在等回包：一条无关的 unsupported 不会被记到这次请求上。
  CHECK(!client.HasAwaitingReply());
  CHECK(!client.FailUnsupported("unrelated", nullptr));
  CHECK(client.snapshot().pending);

  nycdesk::protocol::UnlockServiceGet second_get{};
  nycdesk::protocol::UnlockServiceSet second_set{};
  CHECK(client.TakePending(&second_get, &second_set, &is_set));
  CHECK_EQ(second_get.seq, std::uint32_t{2});
  CHECK(client.HasAwaitingReply());
}

// ---- v1.36 远程解锁请求通道（schema_rev 14 的 unlock / unlock_ack）----
//
// 口令的擦除无法在单测里直接观测（std::string 析构后内存不可访问）；这里钉住的是
// 状态机契约：seq 单调、在途唯一、超时不重置起点、ack 白名单、FailUnsupported 不抢错、
// Reset 清空全部状态并复位 seq 水位。

TEST(unlock_client_request_assigns_seq_and_rejects_busy_and_invalid) {
  UnlockClient client;
  std::uint32_t seq = 0;
  CHECK(client.Request("hunter2-nycd471", &seq));
  CHECK_EQ(seq, std::uint32_t{1});
  CHECK(client.snapshot().pending);
  CHECK(!client.HasAwaitingReply());  // 已登记但未发出：不算在等回包
  std::uint32_t busy_seq = 7;
  CHECK(!client.Request("second", &busy_seq));
  CHECK_EQ(busy_seq, std::uint32_t{7});  // 拒绝时不写 out_seq
  CHECK(!client.Request("", nullptr));
  CHECK(!client.Request(std::string(257, 'a'), nullptr));

  nycdesk::protocol::Unlock request{};
  CHECK(client.TakePending(&request, 100));
  CHECK_EQ(request.action, nycdesk::protocol::ControlAction::Unlock);
  CHECK_EQ(request.seq, std::uint32_t{1});
  CHECK_EQ(request.password, std::string("hunter2-nycd471"));
  CHECK(client.HasAwaitingReply());
  CHECK(!client.TakePending(&request, 100));  // 已被取走

  // 无效请求不消耗 seq 水位：下一条有效请求拿 2。
  nycdesk::protocol::UnlockAck ack{};
  ack.seq = 1;
  ack.ok = true;
  CHECK(client.OnAck(ack));
  std::uint32_t next_seq = 0;
  CHECK(client.Request("pw-two", &next_seq));
  CHECK_EQ(next_seq, std::uint32_t{2});
}

TEST(unlock_client_mark_pending_keeps_seq_and_timeout_start) {
  UnlockClient client;
  std::uint32_t seq = 0;
  CHECK(client.Request("pw-one", &seq));
  nycdesk::protocol::Unlock request{};
  CHECK(client.TakePending(&request, 1000));
  CHECK(!client.ExpirePending(35999));
  client.MarkPending(std::move(request));
  CHECK(request.password.empty());
  CHECK(!client.HasAwaitingReply());
  CHECK(client.snapshot().pending);
  CHECK(!client.FailUnsupported("unrelated", nullptr));  // 没发出去：不抢别人的错

  nycdesk::protocol::Unlock retry{};
  CHECK(client.TakePending(&retry, 2000));
  CHECK_EQ(retry.seq, seq);
  CHECK_EQ(retry.password, std::string("pw-one"));
  // MarkPending 不重置超时起点：起点仍是第一次发出的 1000，不是 2000。
  CHECK(!client.ExpirePending(35999));
  CHECK(client.ExpirePending(36000));
  CHECK(!client.snapshot().pending);
  CHECK(!client.HasAwaitingReply());

  // 超时后迟到的 ack 被忽略（seq 不匹配/无在途），且不伪造结论。
  nycdesk::protocol::UnlockAck late{};
  late.seq = seq;
  late.ok = true;
  CHECK(!client.OnAck(late));
  CHECK(!client.snapshot().have_state);
  CHECK(client.Request("pw-two", nullptr));
}

TEST(unlock_client_ack_error_whitelist_and_stale_seq) {
  struct Case {
    const char* wire;
    UnlockError expected;
  };
  const Case cases[] = {
      {"UNLOCK_WRONG_PASSWORD", UnlockError::WrongPassword},
      {"UNLOCK_NOT_LOCKED", UnlockError::NotLocked},
      {"UNLOCK_UNAVAILABLE", UnlockError::Unavailable},
      {"UNLOCK_DISABLED", UnlockError::Disabled},
      {"UNLOCK_FAILED", UnlockError::Failed},
      {"CAPABILITY_UNSUPPORTED", UnlockError::Unsupported},
      {"VERSION_UNSUPPORTED", UnlockError::Unsupported},
      {"INTERNAL", UnlockError::Failed},
      {"SOMETHING_NEW", UnlockError::Failed},
      {"", UnlockError::Failed},
  };
  for (const Case& item : cases) {
    UnlockClient client;
    std::uint32_t seq = 0;
    CHECK(client.Request("pw", &seq));
    nycdesk::protocol::Unlock request{};
    CHECK(client.TakePending(&request, 0));
    nycdesk::protocol::UnlockAck ack{};
    ack.seq = seq;
    ack.ok = false;
    ack.error_code = item.wire;
    ack.message = "detail";
    CHECK(client.OnAck(ack));
    const UnlockClient::Snapshot snap = client.snapshot();
    CHECK(snap.have_state);
    CHECK(!snap.ok);
    CHECK(snap.error_code == item.expected);
    CHECK_EQ(snap.seq, seq);
    CHECK_EQ(snap.message, std::string("detail"));
    CHECK(!snap.pending);
  }

  UnlockClient client;
  std::uint32_t seq = 0;
  CHECK(client.Request("pw", &seq));
  nycdesk::protocol::Unlock request{};
  CHECK(client.TakePending(&request, 0));
  nycdesk::protocol::UnlockAck wrong{};
  wrong.seq = seq + 99;
  wrong.ok = true;
  CHECK(!client.OnAck(wrong));
  CHECK(!client.snapshot().have_state);
  CHECK(client.HasAwaitingReply());
  nycdesk::protocol::UnlockAck good{};
  good.seq = seq;
  good.ok = true;
  good.message = "done";
  CHECK(client.OnAck(good));
  CHECK(client.snapshot().ok);
  CHECK(client.snapshot().error_code == UnlockError::None);
  CHECK_EQ(client.snapshot().message, std::string("done"));
  CHECK(!client.OnAck(good));  // 重复 ack 不再接受
}

TEST(unlock_client_fail_unsupported_only_with_awaiting_request) {
  UnlockClient client;
  nycdesk::protocol::UnlockAck rejected{};
  CHECK(!client.FailUnsupported("no awaiting", &rejected));
  std::uint32_t seq = 0;
  CHECK(client.Request("pw", &seq));
  CHECK(!client.FailUnsupported("not sent yet", &rejected));
  nycdesk::protocol::Unlock request{};
  CHECK(client.TakePending(&request, 0));
  CHECK(client.FailUnsupported("peer too old", &rejected));
  CHECK_EQ(rejected.seq, seq);
  CHECK(!rejected.ok);
  CHECK_EQ(rejected.error_code, std::string("CAPABILITY_UNSUPPORTED"));
  CHECK_EQ(rejected.message, std::string("peer too old"));
  const UnlockClient::Snapshot snap = client.snapshot();
  CHECK(snap.have_state);
  CHECK(!snap.ok);
  CHECK(snap.error_code == UnlockError::Unsupported);
  CHECK_EQ(snap.seq, seq);
  CHECK(!snap.pending);
  CHECK(!client.FailUnsupported("second", nullptr));
}

TEST(unlock_client_reset_clears_state_and_seq_watermark) {
  UnlockClient client;
  std::uint32_t seq = 0;
  CHECK(client.Request("pw", &seq));
  nycdesk::protocol::Unlock request{};
  CHECK(client.TakePending(&request, 0));
  nycdesk::protocol::UnlockAck ack{};
  ack.seq = seq;
  ack.ok = true;
  CHECK(client.OnAck(ack));
  CHECK(client.Request("pw2", &seq));
  client.Reset();
  const UnlockClient::Snapshot snap = client.snapshot();
  CHECK(!snap.have_state);
  CHECK(!snap.ok);
  CHECK(snap.error_code == UnlockError::None);
  CHECK_EQ(snap.seq, std::uint32_t{0});
  CHECK(!snap.pending);
  CHECK_EQ(snap.message, std::string(""));
  nycdesk::protocol::Unlock leftover{};
  CHECK(!client.TakePending(&leftover, 0));
  std::uint32_t first_after_reset = 0;
  CHECK(client.Request("pw3", &first_after_reset));
  CHECK_EQ(first_after_reset, std::uint32_t{1});
}
