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
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/session/lock_share_report.hpp"
#include "nycdesk/session/session_control.hpp"

namespace {

using nycdesk::Status;
using nycdesk::session::PrivacyScreenClient;
using nycdesk::session::PrivacyScreenControl;
using nycdesk::session::PrivacyScreenOutcome;
using nycdesk::session::PrivacyScreenResult;
using nycdesk::session::SessionControlBackend;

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

  Status SetPrivacyScreen(bool enabled, PrivacyScreenResult* result) override {
    ++privacy_calls;
    privacy_log.push_back(enabled);
    last_enabled = enabled;
    if (result != nullptr) {
      result->outcome = outcome;
      result->os_error = privacy_error;
    }
    return privacy_status;
  }

  int lock_calls{0};
  int privacy_calls{0};
  bool last_enabled{false};
  std::vector<bool> privacy_log;

  Status lock_status{Status::Ok};
  std::uint32_t lock_error{0};
  Status privacy_status{Status::Ok};
  PrivacyScreenOutcome outcome{PrivacyScreenOutcome::Applied};
  std::uint32_t privacy_error{0};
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
