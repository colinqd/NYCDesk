// 注入前的前置条件判定（纯逻辑，无 windows.h，可在 MinGW 单测里跑）。
//
// 为什么这条判据必须是纯函数：2026-11-30 的事故是「解锁服务在**未锁屏**的会话里把口令
// 字符打进了用户正在打字的窗口」——而那段代码当时唯一的检查是 OpenInputDesktop 能不能
// 成功打开。闸门写成纯函数之后，四条拒绝路径都能在单测里钉住，不需要（也不允许）在
// 用户桌面上做真注入去「验证」它。
//
// 判据（键鼠注入，缺一不可）：
//   1. 目标会话里有 LogonUI.exe（口令框所在的**安全桌面**已经接管输入）；
//   2. OpenInputDesktop 拿到的桌面名是 Winlogon（安全桌面）—— 不是 "Default"；
//   3. 目标会话就是当前活动控制台会话。
//
// 为什么第 1 条不是「读 WTSINFOEX 的 SessionFlags」：那个字段的实测记录互相矛盾
// （NYCD-322 现场两种状态都读到 0；本批同一台机器解锁态读到 1），而 `WTS_SESSIONSTATE_LOCK`
// 恰好是 0 —— 一个被实测到「读到过假值」的字段不能当唯一判据。见 session_lock_win.cpp 文件头。
//
// 为什么「解锁」走另一条判定（EvaluateUnlockPreconditions）：解锁的执行者是**会话内助手**，
// 它能显式打开 Winlogon 桌面并切过去；服务（会话 0）连目标会话的 winsta0 都看不到，
// 在这里要求「此刻输入桌面就是 Winlogon」会把功能变成永远不可用（NYCD-322 的现场）。
// 再加一条资源判据：同一时刻只允许一个注入者（抢不到就拒绝，不排队）。
//
// 判据之间是「与」的关系，但**报错只报第一个不满足的**：调用方要一个明确的理由去写日志，
// 而不是一句"注入被拒绝"再让人猜。

#ifndef NYCDESK_UNLOCK_INJECT_GUARD_HPP_
#define NYCDESK_UNLOCK_INJECT_GUARD_HPP_

#include <string>
#include <string_view>

namespace nycdesk {
namespace unlock {

// 注入前的现场事实。logonui_alive 用 false 表示「查不到/没在跑」——查不到时**不放行**，
// 「查不到」和「确定没锁」在安全上是同一个答案：不打字。
struct InjectPreconditions {
  bool logonui_alive{false};
  std::string desktop_name;  // OpenInputDesktop 的 UOI_NAME；空 = 没拿到
  int target_session{-1};
  int active_session{-1};
  bool injector_busy{false};
};

// 解锁的现场事实：**不含**桌面名。助手在目标会话里自己能打开并切到 Winlogon，
// 所以这里只判「有没有安全桌面」「是不是活动会话」「有没有并发注入者」。
struct UnlockPreconditions {
  bool logonui_alive{false};
  // 探测是否给出了结论。非提权调用方对 SYSTEM 进程判不了会话归属 → false（**不猜**）。
  bool logonui_known{false};
  int target_session{-1};
  int active_session{-1};
  bool injector_busy{false};
};

enum class InjectRefusal {
  None,
  // 有别的注入者占着这一拍。
  InjectorBusy,
  // 会话没锁：此时输入应走主控端的常规注入通道，服务不该替它打字。
  SessionNotLocked,
  // 锁着，但活动桌面不是 Winlogon（例如锁屏被 UAC 覆盖、或会话刚切走）。
  DesktopNotSecure,
  // 目标会话不是当前活动会话：字符会打到别人桌上去。
  SessionNotActive,
};

// 桌面名是不是安全桌面（大小写不敏感地等于 "Winlogon"）。
bool IsSecureDesktopName(std::string_view name) noexcept;

// 判定。顺序：busy → 未锁 → 非安全桌面 → 非活动会话。
InjectRefusal EvaluateInjectPreconditions(const InjectPreconditions& facts) noexcept;

// 解锁的判定。顺序：busy → 非活动会话 → 没有安全桌面（未锁）。
// 不判桌面名：那是助手的工作，判在这里只会让功能在时钟锁屏态永远不可用。
InjectRefusal EvaluateUnlockPreconditions(const UnlockPreconditions& facts) noexcept;

// 稳定机读理由，写进日志（`inject_refused reason=...`）。这是运维唯一能 grep 的东西，
// 所以取值固定，不随文案变。
const char* InjectRefusalReason(InjectRefusal refusal) noexcept;

// 给人看的说明（写回对端的 detail 字段；**不包含**任何口令相关内容）。
const char* InjectRefusalMessage(InjectRefusal refusal) noexcept;

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_INJECT_GUARD_HPP_
