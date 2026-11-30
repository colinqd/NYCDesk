// 注入前置条件判定的实现（纯逻辑）。
//
// 这里的每一条都是「曾经可能放过、现在必须拦住」的具体情形：
//   * 未锁屏还注入 —— 2026-11-30 的真实事故：口令字符打进了用户正在打字的 Chrome；
//   * 桌面名不是 Winlogon —— 锁屏被 UAC 安全桌面顶掉、或会话在两次请求之间切走了，
//     此时 OpenInputDesktop 依然能成功，但落点已经不是登录框；
//   * 目标会话不是活动会话 —— 多会话机器上会把字符打到别人的桌面；
//   * 并发注入者 —— 两个来源同时打字，字符会交错。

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
  if (!facts.session_locked) {
    return InjectRefusal::SessionNotLocked;
  }
  if (!IsSecureDesktopName(facts.desktop_name)) {
    return InjectRefusal::DesktopNotSecure;
  }
  if (facts.target_session < 0 || facts.target_session != facts.active_session) {
    return InjectRefusal::SessionNotActive;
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

}  // namespace unlock
}  // namespace nycdesk
