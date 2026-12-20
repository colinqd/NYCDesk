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
using nycdesk::unlock::InjectRefusalReason;
using nycdesk::unlock::IsSecureDesktopName;
using nycdesk::unlock::UnlockPreconditions;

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
