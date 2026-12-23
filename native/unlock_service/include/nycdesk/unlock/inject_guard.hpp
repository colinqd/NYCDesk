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
#include <vector>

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

// 注入口令的步骤。**顺序是契约**，不是实现细节。
//
// 2026-12-21 窗口 4 之后删掉了两道 UIA 前置（等凭据框 / 聚焦口令框）：现场
// `口令框聚焦 ok=0`（IsPassword / Edit / 焦点元素三级全不命中）—— **UIA 在安全桌面上
// 定位不到凭据控件是常态**，同类产品（RustDesk 的 os_login、CrossDesk 的 service 转发）
// 根本不定位控件：确认「自己在安全桌面上」之后直接打字 + 回车。
//
// 安全论证随之改口径：护栏的职责是「字符不会落到用户应用上」，而这一点由
// **「已 SwitchDesktop(Winlogon) + LogonUI 存活」**保证（见 EvaluateUnlockPreconditions）——
// 输入进了安全桌面，物理上到不了用户窗口。UIA 聚焦检查是过度设计，而且它失败反而让
// 功能整条不可用。
enum class UnlockStep {
  // 先把 LogonUI 的登录窗口激活：安全桌面上 `GetForegroundWindow` 返回空（win32=18），
  // SendInput 没有落点 —— 2026-12-21 现场 `switched=0 foreground=?` 就是这个。
  // 激活之后按键才有地方可落，幕布也才会被掀开。
  Activate,
  Wake,                // 一次 Enter：让「只有壁纸」的锁屏把口令框显示出来
  Type,                // 逐码元输入口令（不定位控件：安全桌面本身就是边界）
  Submit,              // 一次 Enter：提交
};

// 返回注入口令的步骤序列。调用方必须**在切到安全桌面之后**才执行它。
//
// 为什么把顺序做成返回值而不是直接写几行调用：2026-12-21 真机，切到 Winlogon 之后
// 直接打字，9.1 秒里什么都没发生（`等待解锁超时 waited_ms=9141`）——口令落在
// 「只有壁纸、口令框还没出现」的锁屏上。用户两次现场报告也是「画面没进解锁画面」
// 「没有密码输入框」。顺序错了没有任何编译期信号，所以让单测能钉住它。
//
// 为什么唤醒键无条件发：口令框已经出现时，空口令框上的一个 Enter 只是重新显示它，
// 没有副作用；而漏发一次的代价是整个解锁功能不可用。
std::vector<UnlockStep> PlanUnlockSteps();

// 这个窗口是不是登录界面的**凭据面**（决定「能不能开始打字」）。
//
// 判据两条，任一成立即可：
//   1. 它属于 LogonUI 进程（`logonui_pid`）—— **进程身份跨 Windows 版本稳定**；
//   2. 类名含 "credential"（大小写不敏感）—— 老版本/其它实现的类名。
//
// 为什么不能只认类名：2026-12-21 真机窗口 2 的实测类名是 `LogonUI Logon Window`，
// **不含 credential** —— 只认类名的护栏三次全部 3s 超时退出（好在它按设计拒绝了盲打，
// 一个字符都没发出去）。类名是实现的细节，换一个 Windows 版本就可能变；进程身份不会。
//
// 为什么「有 LogonUI 的窗口」这条在这里成立、而当初我否掉它：当初的理由是「壁纸态下
// LogonUI 的锁屏窗口本来就在，拿它当判据等于没判」。但护栏要保证的**不是**「口令框
// 一定已经画好」，而是「字符不会落到用户的应用上」—— 属于 LogonUI 的窗口满足这一条。
// 口令框有没有画好由「先 Wake、再等 300ms」负责，两件事分开判。
bool IsCredentialWindow(bool visible, unsigned long owner_pid, unsigned long logonui_pid,
                        std::string_view class_name) noexcept;

// 口令框的候选（UIA 树里的一个可编辑元素）。定位器只做排序，不碰 COM —— 这样
// 「选哪一个」能被单测钉住，而「怎么枚举出来」留在平台层。
struct CredentialEditCandidate {
  bool enabled{false};            // 禁用元素收不到输入
  bool offscreen{false};          // 不可见的元素打字也进不去
  bool has_value_pattern{false};  // 没有 ValuePattern：读不到字符数，也写不进去
  bool is_password{false};        // UIA 的 IsPassword 标志（最像口令框，但可能不设）
  bool keyboard_focusable{false}; // 能不能接键盘焦点（打字真正需要的那条性质）
  bool focused{false};            // 现在就有焦点（最强的证据）
};

// 从候选里挑一个，返回下标；-1 = 没有可用候选（调用方报 unknown，不猜）。
//
// 为什么需要它：2026-12-21 窗口 4 的 `len=0 verdict=unknown UIA 在凭据面里找不到口令框
// （IsPassword）` —— 凭据面窗口找到了，但 UIA 树里没有带 IsPassword 的元素。定位器只认
// 一个属性，属性一变整条功能就不可用；而打字真正需要的性质是「能接键盘焦点」。
// 排序：有焦点 > IsPassword > 可聚焦；同分取下标最小（顺序稳定，日志可复现）。
int ChooseCredentialEdit(const CredentialEditCandidate* candidates, std::size_t count) noexcept;

// 口令框里读到的字符数怎么解读。**只读长度，不读内容** —— 日志里永远只有这个数。
//
// 为什么需要它：2026-12-21 真机窗口 3，护栏认到凭据面、Type/Submit 真执行，但 9.187s
// 之后仍锁着（wrong_password）。现有日志分不清两种完全不同的现场：
//   * 字符根本没进框（焦点不在口令框 / 框还没画好）→ 要修注入路径；
//   * 字符进了框但口令被拒（口令错 / 账户策略）→ 要修口令来源。
// 长度 0 与长度 >0 正好把这两者分开。
enum class CredentialTextVerdict {
  Unknown,     // 读不到（UIA 不可用 / 找不到口令框）—— 不猜
  NotReached,  // 长度 0：字符没进框
  Reached,     // 长度 > 0：字符进了框（此时仍锁 = 口令被拒）
};

CredentialTextVerdict InterpretCredentialTextLength(bool known, unsigned long length) noexcept;

// 稳定机读名（写进日志，运维 grep 用）：unknown / not_reached / reached。
const char* CredentialTextVerdictName(CredentialTextVerdict verdict) noexcept;

// 给人看的说明（写回对端的 detail 字段；**不包含**任何口令相关内容）。
const char* InjectRefusalMessage(InjectRefusal refusal) noexcept;

// SendInput 撞上「线程桌面不是当前输入桌面」时的重试判据（纯逻辑）。
//
// 2026-12-23 17:19:12 现场：锁屏瞬间输入桌面在 Default 与 Winlogon 之间来回切
// （Default → Winlogon → Default 幕布 → Winlogon），助手绑上瞬态 Winlogon 后系统切回
// Default，`SendInput(Enter)` 返回 win32=5（ERROR_ACCESS_DENIED），助手退出码 4，
// 宿主一次失败就放弃，机器停在锁屏。
//
// 只对 win32=5 重试：它表示「线程桌面不是当前输入桌面」，等系统切回 Winlogon 并重绑
// 就能成功；其它错误（UIPI、参数非法等）重试也不会好。次数有界，不无限循环。
constexpr int kSendInputMaxAttempts = 3;
constexpr unsigned long kWin32AccessDenied = 5;
bool ShouldRetrySendInput(unsigned long win32_error, int attempt) noexcept;

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_INJECT_GUARD_HPP_
