// 注入环境闸门（2026-11-30 事故后定）。
//
// 事故：本机跑压测时被控宿主带着真实注入后端起来，客户端发来的一条输入落进了用户当时
// 的焦点窗口（Chrome），用户看到屏幕上自己冒出一个 a。
//
// 现在**只剩一处在用**这道判定（2026-12-01 收敛后）：
//   1. Windows 平台层 `win_media/input_win.cpp` 的 Send()：挡住"往用户真实桌面打字"这条路。
//
// 收掉的三处：宿主输入路径（Linux 宿主只认 --allow-input）、客户端的
// --input-script/--text-script 回放（同样由上面那道兜底，不再自己判），以及
// `nycdesk_client --input-selftest`——它是唯一会往**当前前台窗口**打一个真实 `A` 的产品
// CLI 入口，也就是「幽灵 a」的形态，2026-12-01 整条删除而不是加闸门（闸门由人打开，
// 而事故不需要两次）。要验输入链路走 `--input-script` + 测试宿主，规则见
// docs/test-injection-gate.md。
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
