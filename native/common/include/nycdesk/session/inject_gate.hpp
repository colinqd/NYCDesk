// 注入环境闸门（2026-11-30 事故后定）。
//
// 事故：本机跑压测时被控宿主带着真实注入后端起来，客户端发来的一条输入落进了用户当时
// 的焦点窗口（Chrome），用户看到屏幕上自己冒出一个 a。
//
// 现在**只剩一处在用**这道判定（2026-12-21 收敛后）：
//   `nycdesk_client --input-script/--text-script` 回放 —— 它会把 Input 发给一台真实宿主，
//   而宿主往往就是用户正在用的这台机器。
//
// 收掉的四处：宿主输入路径（只认 --allow-input）、Windows 平台层 `WinInput::Send()`
// （2026-12-21 删，理由见 `win_media/input_win.cpp`：它挡的是产品，而事故的形态是
// 「测试/压测不该有注入能力」）、`--input-selftest`（2026-12-01 整条删除，它才是往当前
// 前台窗口打一个真实 `A` 的入口），以及随之一起删掉的 `inject_gate_test`。
//
// 回放脚本这条**本身也该删**（测试能力不该留在产品 CLI 里），只是还没轮到它；
// 在那之前它仍要过这道判定，规则见 docs/test-injection-gate.md。
//
// 理由还是同一条：需要两个开关才能开的功能等于没开，而"能用一个环境变量绕过"的护栏
// 本身也不算护栏——产品开关只能有一个。
//
// 为什么这个判定放在 common：多处要用同一份口径，各写一份迟早漂移，
// 而漂移的表现是"一边以为关着、另一边以为开着"——正是这次事故的形态。

#ifndef NYCDESK_SESSION_INJECT_GATE_HPP_
#define NYCDESK_SESSION_INJECT_GATE_HPP_



namespace nycdesk {
namespace session {

/**
 * 进程环境是否显式允许注入（NYCDESK_ALLOW_INJECT=1）。
 *
 * 实现在 .cpp：这一条判断在 Windows 上要走 Win32 环境变量 API，而 <windows.h> 会把
 * `SendMessage` 变成 `SendMessageA` —— 本仓库的 Channel 恰好有同名方法，头文件里引 windows.h
 * 会直接炸掉两个薄壳（实测 C2039）。判断只有一处，放 .cpp 里传出去最省事。
 */
bool AllowInjectEnv() noexcept;

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_INJECT_GATE_HPP_
