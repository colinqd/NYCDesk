// 注入前置条件判定用例（纯逻辑，不碰真桌面、不调 SendInput）。
//
// 2026-11-30 事故：解锁服务在未锁屏的会话里把口令字符打进了用户正在打字的窗口。
// 这里把四条拒绝路径与一条放行路径逐条钉死 —— 安全闸门不许只靠"看起来没问题"。
//
// 判据的数据来源见 native/unlock_service/src/session_lock_win.cpp 文件头：锁态只有两条
// 现场事实（LogonUI 存活 / 输入桌面名是 Winlogon），WTSSessionInfoEx 的 SessionFlags 在
// 开发机上恒报「已锁」，两头都不能用（NYCD-322）。

#include "mini_test.hpp"
#include "nycdesk/unlock/inject_guard.hpp"

namespace {

using nycdesk::unlock::EvaluateInjectPreconditions;
using nycdesk::unlock::EvaluateUnlockPreconditions;
using nycdesk::unlock::InjectPreconditions;
using nycdesk::unlock::InjectRefusal;
using nycdesk::unlock::InjectRefusalMessage;
using nycdesk::unlock::ChooseCredentialEdit;
using nycdesk::unlock::CredentialEditCandidate;
using nycdesk::unlock::InjectRefusalReason;
using nycdesk::unlock::CredentialTextVerdict;
using nycdesk::unlock::CredentialTextVerdictName;
using nycdesk::unlock::InterpretCredentialTextLength;
using nycdesk::unlock::IsCredentialWindow;
using nycdesk::unlock::IsSecureDesktopName;
using nycdesk::unlock::PlanUnlockSteps;
using nycdesk::unlock::ShouldRetrySendInput;
using nycdesk::unlock::UnlockPreconditions;
using nycdesk::unlock::UnlockStep;

InjectPreconditions Proper() {
  InjectPreconditions facts{};
  facts.logonui_alive = true;
  facts.desktop_name = "Winlogon";
  facts.target_session = 1;
  facts.active_session = 1;
  facts.injector_busy = false;
  return facts;
}

UnlockPreconditions ProperUnlock() {
  UnlockPreconditions facts{};
  facts.logonui_alive = true;
  facts.target_session = 1;
  facts.active_session = 1;
  facts.injector_busy = false;
  return facts;
}

}  // namespace

TEST(unlock_inject_guard_allows_locked_secure_active) {
  CHECK(EvaluateInjectPreconditions(Proper()) == InjectRefusal::None);
  CHECK_EQ(std::string(InjectRefusalReason(InjectRefusal::None)), std::string("none"));
}

// 拒绝路径 1：会话没锁（事故的现场）。两条锁态证据都不成立。
TEST(unlock_inject_guard_refuses_unlocked_session) {
  InjectPreconditions facts = Proper();
  facts.logonui_alive = false;
  facts.desktop_name = "Default";
  CHECK(EvaluateInjectPreconditions(facts) == InjectRefusal::SessionNotLocked);
  CHECK_EQ(std::string(InjectRefusalReason(InjectRefusal::SessionNotLocked)),
           std::string("session_not_locked"));
  CHECK(InjectRefusalMessage(InjectRefusal::SessionNotLocked)[0] != '\0');
}

// 拒绝路径 2：锁着，但活动桌面不是 Winlogon（UAC 安全桌面顶掉、会话刚切走）。
TEST(unlock_inject_guard_refuses_non_secure_desktop) {
  InjectPreconditions facts = Proper();
  facts.desktop_name = "Default";
  CHECK(EvaluateInjectPreconditions(facts) == InjectRefusal::DesktopNotSecure);
  CHECK_EQ(std::string(InjectRefusalReason(InjectRefusal::DesktopNotSecure)),
           std::string("desktop_not_secure"));

  // 拿不到桌面名（GetUserObjectInformation 失败）按"不安全"处理，不能当成通过了。
  facts.desktop_name.clear();
  CHECK(EvaluateInjectPreconditions(facts) == InjectRefusal::DesktopNotSecure);
}

// 拒绝路径 3：目标会话不是当前活动会话。
TEST(unlock_inject_guard_refuses_inactive_session) {
  InjectPreconditions facts = Proper();
  facts.target_session = 2;
  CHECK(EvaluateInjectPreconditions(facts) == InjectRefusal::SessionNotActive);
  CHECK_EQ(std::string(InjectRefusalReason(InjectRefusal::SessionNotActive)),
           std::string("session_not_active"));

  facts.target_session = -1;  // 查不到会话号同样拒绝
  CHECK(EvaluateInjectPreconditions(facts) == InjectRefusal::SessionNotActive);
}

// 拒绝路径 4：已有注入者占着（不排队）。
TEST(unlock_inject_guard_refuses_when_busy) {
  InjectPreconditions facts = Proper();
  facts.injector_busy = true;
  CHECK(EvaluateInjectPreconditions(facts) == InjectRefusal::InjectorBusy);
  CHECK_EQ(std::string(InjectRefusalReason(InjectRefusal::InjectorBusy)), std::string("busy"));
}

// 锁态证据是「或」：LogonUI 存活时，即使输入桌面还是 Default（时钟锁屏）也不许判成未锁屏，
// 否则功能会在真机上永远不可用（NYCD-322 的第一条现场）。
TEST(unlock_inject_guard_logonui_alone_is_not_unlocked) {
  InjectPreconditions facts = Proper();
  facts.desktop_name = "Default";
  CHECK(EvaluateInjectPreconditions(facts) == InjectRefusal::DesktopNotSecure);

  facts.logonui_alive = false;
  CHECK(EvaluateInjectPreconditions(facts) == InjectRefusal::SessionNotLocked);
}

// 解锁走另一条判定：桌面名不在这里判（助手能显式打开并切到 Winlogon），
// 但「没有安全桌面」必须拒绝 —— 那是唯一能把口令打进用户窗口的情形。
TEST(unlock_unlock_gate_ignores_desktop_name_but_needs_logonui) {
  CHECK(EvaluateUnlockPreconditions(ProperUnlock()) == InjectRefusal::None);

  UnlockPreconditions unlocked = ProperUnlock();
  unlocked.logonui_alive = false;
  CHECK(EvaluateUnlockPreconditions(unlocked) == InjectRefusal::SessionNotLocked);

  UnlockPreconditions other_session = ProperUnlock();
  other_session.target_session = 2;
  CHECK(EvaluateUnlockPreconditions(other_session) == InjectRefusal::SessionNotActive);

  UnlockPreconditions busy = ProperUnlock();
  busy.injector_busy = true;
  CHECK(EvaluateUnlockPreconditions(busy) == InjectRefusal::InjectorBusy);

  // 「探测没给出结论」与「确定没锁」在判定层是同一个答案（不放行），但调用方必须能区分：
  // 前者要回 Unavailable（不是「被控端未锁屏」），后者才是 NotLocked。
  UnlockPreconditions unknown = ProperUnlock();
  unknown.logonui_alive = false;
  unknown.logonui_known = false;
  CHECK(EvaluateUnlockPreconditions(unknown) == InjectRefusal::SessionNotLocked);
  unknown.logonui_known = true;
  CHECK(EvaluateUnlockPreconditions(unknown) == InjectRefusal::SessionNotLocked);
}

TEST(unlock_inject_guard_desktop_name_is_case_insensitive) {
  CHECK(IsSecureDesktopName("Winlogon"));
  CHECK(IsSecureDesktopName("WINLOGON"));
  CHECK(IsSecureDesktopName("winlogon"));
  CHECK(!IsSecureDesktopName("Default"));
  CHECK(!IsSecureDesktopName("Winlogon2"));
  CHECK(!IsSecureDesktopName(""));
  CHECK(!IsSecureDesktopName("Winlog"));
}

// 拒绝理由必须稳定：运维靠它 grep，改文案不许改取值。
TEST(unlock_inject_guard_reason_strings_are_stable) {
  CHECK_EQ(std::string(InjectRefusalReason(InjectRefusal::InjectorBusy)), std::string("busy"));
  CHECK_EQ(std::string(InjectRefusalReason(InjectRefusal::SessionNotLocked)),
           std::string("session_not_locked"));
  CHECK_EQ(std::string(InjectRefusalReason(InjectRefusal::DesktopNotSecure)),
           std::string("desktop_not_secure"));
  CHECK_EQ(std::string(InjectRefusalReason(InjectRefusal::SessionNotActive)),
           std::string("session_not_active"));
}

// 注入口令的步骤顺序是契约：唤醒键与「等凭据框」都必须在打字之前。
// 2026-12-21 真机：切到 Winlogon 之后直接打字，9.1 秒里什么都没发生（等待解锁超时），
// 用户三次现场报告「没见口令框」——顺序错了没有任何编译期信号，只能靠这条用例钉住。
// 打字不依赖 UIA 定位控件。
//
// 2026-12-21 窗口 4 的现场是 `口令框聚焦 ok=0`（IsPassword / Edit / 焦点元素三级全不命中）：
// **UIA 在安全桌面上定位不到凭据控件是常态**，把它当闸门就等于让功能整条不可用。
// 同类产品（RustDesk 的 os_login、CrossDesk 的 service 转发）都不定位控件：确认自己在
// 安全桌面上之后直接打字 + 回车。安全边界由「已切到 Winlogon + LogonUI 存活」保证
// （见 EvaluateUnlockPreconditions），不是由 UIA 保证。
TEST(unlock_plan_types_without_uia_locate) {
  const std::vector<UnlockStep> steps = PlanUnlockSteps();
  CHECK_EQ(steps.size(), static_cast<std::size_t>(4));
  if (steps.size() != 4) {
    return;  // 长度不对时下面的下标断言没有意义，先让上面那条报红（不许越界崩）
  }
  // 激活必须在最前面：安全桌面上 GetForegroundWindow 返回空，不先激活就没有落点，
  // Wake 与 Type 都会打空（2026-12-21 现场 `switched=0 foreground=?` → `len=0`）。
  CHECK(steps[0] == UnlockStep::Activate);
  CHECK(steps[1] == UnlockStep::Wake);
  // Wake 之后直接打字：中间不许再插「等凭据框 / 聚焦口令框」这类 UIA 前置。
  CHECK(steps[2] == UnlockStep::Type);
  // Type 之后直接 Submit：调试截图已删（2026-12-23），中间不再有取证步骤。
  CHECK(steps[3] == UnlockStep::Submit);
}

// 口令框定位：`IsPassword` 不命中时退到「可编辑 + 可聚焦」的候选。
// 2026-12-21 窗口 4 的 `len=0 verdict=unknown UIA 在凭据面里找不到口令框（IsPassword）`
// 就是这条：凭据面窗口找到了，但 UIA 树里没有带 IsPassword 的元素 —— 定位器只认一个属性，
// 属性一变功能就整条不可用，而「能不能接键盘焦点」才是打字真正需要的那条性质。
TEST(unlock_credential_edit_locator_falls_back_to_focusable) {
  // 没有候选：返回 -1（调用方据此报 unknown，不猜）。
  CHECK_EQ(ChooseCredentialEdit(nullptr, 0), -1);

  // 全部不可用（禁用 / 不可见 / 没有 ValuePattern）：一个都不选。
  const CredentialEditCandidate unusable[3] = {
      {false, false, true, true, true, false},   // 禁用
      {true, true, true, true, true, false},     // offscreen
      {true, false, false, true, true, false},   // 没有 ValuePattern（读不到也写不进）
  };
  CHECK_EQ(ChooseCredentialEdit(unusable, 3), -1);

  // 有焦点的那一个优先：焦点就是「键盘输入会落到这里」的直接证据。
  const CredentialEditCandidate focused_wins[2] = {
      {true, false, true, true, true, false},   // 是口令框但没焦点
      {true, false, true, false, true, true},   // 不是口令框但有焦点
  };
  CHECK_EQ(ChooseCredentialEdit(focused_wins, 2), 1);

  // 都没焦点时，IsPassword 优先（口令框比普通编辑框更可能是目标）。
  const CredentialEditCandidate password_wins[2] = {
      {true, false, true, false, true, false},
      {true, false, true, true, false, false},
  };
  CHECK_EQ(ChooseCredentialEdit(password_wins, 2), 1);

  // 既没焦点也不是口令框：可聚焦的优先（不可聚焦的框打字也进不去）。
  const CredentialEditCandidate focusable_wins[2] = {
      {true, false, true, false, false, false},
      {true, false, true, false, true, false},
  };
  CHECK_EQ(ChooseCredentialEdit(focusable_wins, 2), 1);

  // 完全同分：取下标最小的那个（顺序稳定，日志可复现）。
  const CredentialEditCandidate tie[2] = {
      {true, false, true, false, true, false},
      {true, false, true, false, true, false},
  };
  CHECK_EQ(ChooseCredentialEdit(tie, 2), 0);
}

// 口令框字符数的解读：0 与 >0 是两种完全不同的现场（没进框 vs 进了框被拒）。
TEST(unlock_inject_guard_credential_text_verdict) {
  CHECK(InterpretCredentialTextLength(false, 0) == CredentialTextVerdict::Unknown);
  CHECK(InterpretCredentialTextLength(false, 12) == CredentialTextVerdict::Unknown);
  CHECK(InterpretCredentialTextLength(true, 0) == CredentialTextVerdict::NotReached);
  CHECK(InterpretCredentialTextLength(true, 1) == CredentialTextVerdict::Reached);
  CHECK(InterpretCredentialTextLength(true, 12) == CredentialTextVerdict::Reached);
  CHECK_EQ(std::string(CredentialTextVerdictName(CredentialTextVerdict::Unknown)),
           std::string("unknown"));
  CHECK_EQ(std::string(CredentialTextVerdictName(CredentialTextVerdict::NotReached)),
           std::string("not_reached"));
  CHECK_EQ(std::string(CredentialTextVerdictName(CredentialTextVerdict::Reached)),
           std::string("reached"));
}

// 凭据面的识别口径：**属于 LogonUI 进程**，或类名含 "credential"。
//
// 红证（2026-12-21 真机窗口 2）：桌面上唯一的可见顶层窗口是 `LogonUI Logon Window@17888`，
// 类名**不含** credential —— 只认类名的护栏三次全部 3s 超时退出（它按设计拒绝了盲打，
// 一个字符都没发出去，但功能不可用）。所以判据必须加上「属于 LogonUI 进程」这一条。
TEST(unlock_inject_guard_credential_window_owner) {
  constexpr unsigned long kLogonUI = 17888;
  // 真机现场：类名不含 credential，但属于 LogonUI → 必须放行。
  CHECK(IsCredentialWindow(true, kLogonUI, kLogonUI, "LogonUI Logon Window"));
  // 类名口径仍然有效（老版本/其它实现）。
  CHECK(IsCredentialWindow(true, 4242, kLogonUI, "Credential Dialog Xaml Host"));
  CHECK(IsCredentialWindow(true, 4242, kLogonUI, "CREDENTIAL DIALOG XAML HOST"));
  // 用户自己的窗口：两条都不成立 → 拒绝（这是护栏存在的理由）。
  CHECK(!IsCredentialWindow(true, 3448, kLogonUI, "Chrome_WidgetWin_1"));
  CHECK(!IsCredentialWindow(true, 3448, kLogonUI, "Progman"));
  // 不可见的窗口不算：壁纸态下 LogonUI 的窗口可能已经建好但还没显示。
  CHECK(!IsCredentialWindow(false, kLogonUI, kLogonUI, "LogonUI Logon Window"));
  // 拿不到 LogonUI 的 pid 时只剩类名口径，不许因为 pid 未知就放行一切。
  CHECK(!IsCredentialWindow(true, 17888, 0, "LogonUI Logon Window"));
  CHECK(!IsCredentialWindow(true, 0, 0, ""));
}

// SendInput 重试判据：只对 win32=5（线程桌面不是当前输入桌面）重试，且有界。
//
// 红证（2026-12-23 17:19:12）：锁屏瞬间输入桌面 Default → Winlogon → Default 幕布 →
// Winlogon 来回切，助手绑上瞬态 Winlogon 后系统切回 Default，`SendInput(Enter)` 返回
// win32=5，助手退出码 4，宿主不重试，机器停在锁屏。重试必须只认这一种错误：UIPI 等
// 其它错误重试也不会好，而无限重试会把一次失败拖成卡死。
TEST(unlock_inject_guard_send_input_retry_only_on_access_denied_and_bounded) {
  // win32=5 且还有次数：重试。
  CHECK(ShouldRetrySendInput(5, 1));
  CHECK(ShouldRetrySendInput(5, 2));
  // 用满 kSendInputMaxAttempts 次之后不再重试（有界，不无限循环）。
  CHECK(!ShouldRetrySendInput(5, 3));
  CHECK(!ShouldRetrySendInput(5, 4));
  // 非法 attempt：不重试。
  CHECK(!ShouldRetrySendInput(5, 0));
  CHECK(!ShouldRetrySendInput(5, -1));
  // 其它错误一律不重试（白名单，不是黑名单）：0 / 87(ERROR_INVALID_PARAMETER) /
  // 122(ERROR_INSUFFICIENT_BUFFER) / 170(ERROR_BUSY) 都不是「桌面切走了」。
  CHECK(!ShouldRetrySendInput(0, 1));
  CHECK(!ShouldRetrySendInput(87, 1));
  CHECK(!ShouldRetrySendInput(122, 1));
  CHECK(!ShouldRetrySendInput(170, 1));
  static_assert(nycdesk::unlock::kSendInputMaxAttempts == 3, "重试次数必须是有界的 3 次");
  static_assert(nycdesk::unlock::kWin32AccessDenied == 5UL, "只认 ERROR_ACCESS_DENIED");
}
