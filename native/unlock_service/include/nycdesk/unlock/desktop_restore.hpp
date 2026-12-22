// 桌面看门狗的判据（纯逻辑）。
//
// 为什么单独抽出来：这条判据的三种「不该动手」都来自真实现场，而它们全都长得像
// 「该动手」—— 抽成纯函数才能在 MinGW 单测里逐条钉住，不用真锁一次屏幕去试。
#pragma once

#include <string>

namespace nycdesk::unlock {

// 现在要不要把输入桌面从安全桌面切回 Default。
//
// 四条都要成立：
//   1. `armed` —— 我们确实发起过解锁尝试。UAC 的安全桌面**也叫 Winlogon**，而那时会话
//      是解锁态、LogonUI 也不在，与「我们的助手把桌面留在 Winlogon 上」在判据上完全一样；
//      无条件切会把用户正在确认的 UAC 提示弄没。
//   2. `logonui_known` —— 「LogonUI 不在」只有在枚举完整时才算数。判错方向的代价不对称：
//      误切会把锁屏界面弄没，不切只是多黑一会儿。
//   3. `!logonui_running` —— 还锁着的时候 `SwitchDesktop(Default)` 必然失败（2026-12-22
//      Captain 实测：解锁之后从普通进程调用完全成功），而且会把用户正在输的口令界面弄没。
//   4. 输入桌面确实是安全桌面 —— 已经在 Default 上就什么都不做；别的桌面名（屏保之类）
//      不是我们造成的，不碰。
bool ShouldRestoreDefaultDesktop(const std::string& input_desktop, bool logonui_known,
                                 bool logonui_running, bool armed);

}  // namespace nycdesk::unlock
