// 本地键鼠禁用（schema_rev 38）：WH_KEYBOARD_LL + WH_MOUSE_LL 低级钩子。
//
// 只吞**非注入**事件（本地物理键鼠），放行带 LLKHF_INJECTED / LLMHF_INJECTED
// （或 LOWER_IL_INJECTED）标志的远程 SendInput —— 否则隐私屏一开就把远程控制自己关掉。
//
// 钩子必须装在带消息循环的线程上：本模块由遮罩线程（session_control_win.cpp 的
// RunOverlayThread，已有 GetMessageW 循环）通过自定义窗口消息同步调用，不另起线程。
//
// 逃生口与局限（如实写在这里，不假装钩子能挡住一切）：
//   * Ctrl+Alt+Del（SAS）由系统直接送到 Winlogon 安全桌面，钩子不跨桌面，拦不了 ——
//     这是天然逃生口；
//   * Raw Input / 驱动级输入可能绕过低级钩子；
//   * 触摸 / 笔转鼠标事件是否带 INJECTED 标志需真机验证。

#ifndef NYCDESK_WIN_MEDIA_INPUT_BLOCK_WIN_HPP_
#define NYCDESK_WIN_MEDIA_INPUT_BLOCK_WIN_HPP_

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace nycdesk {
namespace platform {

// 在**调用线程**上装两个低级钩子（调用线程必须有消息循环）。返回 true = 两个都装上。
// 失败时 *os_error 带 GetLastError（0 = 无）。
bool InstallInputBlockHooks(DWORD* os_error);

// 在**调用线程**上撤掉两个钩子（幂等）。
void UninstallInputBlockHooks();

// 钩子当前是否装着（任意线程可读）。
bool InputBlockHooksInstalled() noexcept;

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_INPUT_BLOCK_WIN_HPP_
