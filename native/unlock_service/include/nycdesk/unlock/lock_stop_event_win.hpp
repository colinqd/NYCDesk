// 锁屏共享的「停止」事件：起助手之前必须清回未置位。
//
// 2026-12-21 的根因（Captain 定位）：`stop` 是**手动复位**的命名事件，跨进程共享；
// `Stop()` 只 `SetEvent` 从不 `ResetEvent`，而手动复位事件一旦置位就**永远保持置位**。
// 助手循环第一件事就是 `WaitForMultipleObjects({stop, input}, ...)`，看到已置位立刻
// `WAIT_OBJECT_0` → 打「宿主要求停止，退出」→ 退出。
//
// 于是：**只要历史上发生过一次 Stop()，之后每一个新助手都会在首帧后几十毫秒自杀**。
// 现场 `helper-1.log` 里每一次都是「切到安全桌面 → 首帧 → 23~48ms 后宿主要求停止」，
// 而宿主侧没有任何 `share=lost`、`frame_id` 冻结 —— 宿主以为通道还活着，助手已经退了。
// 这也解释了为什么把 GDI 换成 DDA 完全没用：助手根本没活到能连续出帧。
//
// 所以这个函数只做一件事：把事件清回未置位，并把「之前是不是置位的」回报出来 ——
// 那个布尔值就是「上一轮的停止信号漏到了这一轮」的直接证据，值得进日志。

#ifndef NYCDESK_UNLOCK_LOCK_STOP_EVENT_WIN_HPP_
#define NYCDESK_UNLOCK_LOCK_STOP_EVENT_WIN_HPP_

namespace nycdesk {
namespace unlock {

// `stop_event` 是 HANDLE（用 void* 传，避免这个头把 windows.h 带进纯逻辑层）。
// 返回 true = 调用前它是置位的（说明上一轮 Stop 的信号还留着）。
bool ResetLockShareStopEvent(void* stop_event) noexcept;

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_LOCK_STOP_EVENT_WIN_HPP_
