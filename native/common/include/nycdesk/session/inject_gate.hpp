// 注入环境闸门（2026-11-30 事故后定）。
//
// 事故：本机跑压测时被控宿主带着真实注入后端起来，客户端发来的一条输入落进了用户当时
// 的焦点窗口（Chrome），用户看到屏幕上自己冒出一个 a。
//
// 三条纪律落在这里与平台层：
//   1. 任何注入都必须进程环境里有 NYCDESK_ALLOW_INJECT=1（平台层 Send() 自己再判一次，
//      这样测试夹具/未来的调用方绕不过去）；
//   2. CLI 必须显式 --allow-input（两个平台都一样，"长驻"不等于"默认放权"）；
//   3. 压测只允许用激励图/合成帧，不抓真实桌面。
//
// 为什么这个判定放在 common：host 与 client 两个薄壳都要用同一份口径，各写一份迟早漂移，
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
