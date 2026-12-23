// 注入前置条件判定的实现（纯逻辑）。
//
// 这里的每一条都是「曾经可能放过、现在必须拦住」的具体情形：
//   * 未锁屏还注入 —— 2026-11-30 的真实事故：口令字符打进了用户正在打字的 Chrome；
//   * 桌面名不是 Winlogon —— 锁屏被 UAC 安全桌面顶掉、或会话在两次请求之间切走了，
//     此时 OpenInputDesktop 依然能成功，但落点已经不是登录框；
//   * 目标会话不是活动会话 —— 多会话机器上会把字符打到别人的桌面；
//   * 并发注入者 —— 两个来源同时打字，字符会交错。
//
// 「锁着」的证据只有两条现场事实（见 session_lock_win.cpp 文件头）：LogonUI 存活、
// 或者输入桌面已经叫 Winlogon。WTSSessionInfoEx 的 SessionFlags 不用 —— 它的实测记录
// 互相矛盾（NYCD-322 两种状态都读到 0；本批解锁态读到 1），只留作日志证据。

#include "nycdesk/unlock/inject_guard.hpp"

#include <cctype>

namespace nycdesk {
namespace unlock {
namespace {

char LowerAscii(char value) noexcept {
  return static_cast<char>(std::tolower(static_cast<unsigned char>(value)));
}

}  // namespace

bool IsSecureDesktopName(std::string_view name) noexcept {
  constexpr std::string_view kSecure = "winlogon";
  if (name.size() != kSecure.size()) {
    return false;
  }
  for (std::size_t index = 0; index < kSecure.size(); ++index) {
    if (LowerAscii(name[index]) != kSecure[index]) {
      return false;
    }
  }
  return true;
}

InjectRefusal EvaluateInjectPreconditions(const InjectPreconditions& facts) noexcept {
  if (facts.injector_busy) {
    return InjectRefusal::InjectorBusy;
  }
  // 两条锁态证据都不成立 = 未锁屏：此时字符会进用户自己的窗口。
  if (!facts.logonui_alive && !IsSecureDesktopName(facts.desktop_name)) {
    return InjectRefusal::SessionNotLocked;
  }
  if (!IsSecureDesktopName(facts.desktop_name)) {
    // 锁着，但这一侧看到的桌面不是 Winlogon（时钟锁屏的输入桌面就是 Default）。
    // 键鼠注入没有「切过去再打字」这一层，所以照样拒绝。
    return InjectRefusal::DesktopNotSecure;
  }
  if (facts.target_session < 0 || facts.target_session != facts.active_session) {
    return InjectRefusal::SessionNotActive;
  }
  return InjectRefusal::None;
}

InjectRefusal EvaluateUnlockPreconditions(const UnlockPreconditions& facts) noexcept {
  if (facts.injector_busy) {
    return InjectRefusal::InjectorBusy;
  }
  if (facts.target_session < 0 || facts.target_session != facts.active_session) {
    return InjectRefusal::SessionNotActive;
  }
  // 没有 LogonUI = 没有安全桌面 = 不需要（也不能）解锁。锁屏与 LogonUI 启动之间有几百毫秒的
  // 空窗，那段时间里如实说「未锁屏」比猜一个「锁着」安全。
  if (!facts.logonui_alive) {
    return InjectRefusal::SessionNotLocked;
  }
  return InjectRefusal::None;
}

const char* InjectRefusalReason(InjectRefusal refusal) noexcept {
  switch (refusal) {
    case InjectRefusal::None:
      return "none";
    case InjectRefusal::InjectorBusy:
      return "busy";
    case InjectRefusal::SessionNotLocked:
      return "session_not_locked";
    case InjectRefusal::DesktopNotSecure:
      return "desktop_not_secure";
    case InjectRefusal::SessionNotActive:
      return "session_not_active";
  }
  return "unknown";
}

const char* InjectRefusalMessage(InjectRefusal refusal) noexcept {
  switch (refusal) {
    case InjectRefusal::None:
      return "";
    case InjectRefusal::InjectorBusy:
      return "已有注入者占用本机注入通道，本次请求被拒绝（不排队）";
    case InjectRefusal::SessionNotLocked:
      return "目标会话不是锁屏态，拒绝在用户桌面上注入";
    case InjectRefusal::DesktopNotSecure:
      return "当前活动桌面不是登录安全桌面（Winlogon），拒绝注入";
    case InjectRefusal::SessionNotActive:
      return "目标会话不是当前活动会话，拒绝注入";
  }
  return "注入被拒绝（未知原因）";
}

bool ShouldRetrySendInput(unsigned long win32_error, int attempt) noexcept {
  if (win32_error != kWin32AccessDenied) {
    return false;
  }
  return attempt >= 1 && attempt < kSendInputMaxAttempts;
}

std::vector<UnlockStep> PlanUnlockSteps() {
  return {UnlockStep::Activate, UnlockStep::Wake, UnlockStep::Type, UnlockStep::Submit};
}

int ChooseCredentialEdit(const CredentialEditCandidate* candidates, std::size_t count) noexcept {
  int best = -1;
  int best_score = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const CredentialEditCandidate& candidate = candidates[i];
    // 三条硬条件：禁用 / 不可见 / 没有 ValuePattern 的框，选了也打不进、读不到。
    if (!candidate.enabled || candidate.offscreen || !candidate.has_value_pattern) {
      continue;
    }
    // 软排序：有焦点（键盘输入真的会落到这里）> IsPassword（最像口令框）> 可聚焦。
    const int score = (candidate.focused ? 4 : 0) + (candidate.is_password ? 2 : 0) +
                      (candidate.keyboard_focusable ? 1 : 0);
    if (best < 0 || score > best_score) {
      best_score = score;
      best = static_cast<int>(i);
    }
  }
  return best;
}

CredentialTextVerdict InterpretCredentialTextLength(bool known, unsigned long length) noexcept {
  if (!known) {
    return CredentialTextVerdict::Unknown;
  }
  return length == 0 ? CredentialTextVerdict::NotReached : CredentialTextVerdict::Reached;
}

const char* CredentialTextVerdictName(CredentialTextVerdict verdict) noexcept {
  switch (verdict) {
    case CredentialTextVerdict::Unknown:
      return "unknown";
    case CredentialTextVerdict::NotReached:
      return "not_reached";
    case CredentialTextVerdict::Reached:
      return "reached";
  }
  return "unknown";
}

namespace {

bool ClassNameLooksLikeCredential(std::string_view name) noexcept {
  constexpr std::string_view kNeedle = "credential";
  if (name.size() < kNeedle.size()) {
    return false;
  }
  for (std::size_t start = 0; start + kNeedle.size() <= name.size(); ++start) {
    bool match = true;
    for (std::size_t offset = 0; offset < kNeedle.size(); ++offset) {
      if (LowerAscii(name[start + offset]) != kNeedle[offset]) {
        match = false;
        break;
      }
    }
    if (match) {
      return true;
    }
  }
  return false;
}

}  // namespace

bool IsCredentialWindow(bool visible, unsigned long owner_pid, unsigned long logonui_pid,
                        std::string_view class_name) noexcept {
  if (!visible) {
    return false;
  }
  if (logonui_pid != 0 && owner_pid == logonui_pid) {
    return true;
  }
  return ClassNameLooksLikeCredential(class_name);
}

}  // namespace unlock
}  // namespace nycdesk
