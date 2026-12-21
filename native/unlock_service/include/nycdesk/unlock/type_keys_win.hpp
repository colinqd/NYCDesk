// 口令的「字符 → 击键」规划：安全桌面上的密码框只认按键，不认文本。
//
// 2026-12-21 的现场对照（用户原话）：「通过解锁按钮输入密码，提示密码错误；直接输入到
// 密码窗口可以解锁。」两条路唯一的差别就是注入方式 —— 手动敲键盘走扫描码，
// 我们的 `TypePassword` 走 `KEYEVENTF_UNICODE`（WM_CHAR）。LogonUI 的密码框是 DirectUI
// 自绘，这类控件经常只处理按键消息，于是字符一个都没进去，提交的是空口令 → wrong_password。
//
// 所以规划这一步要按**目标窗口的键盘布局**把字符反查成「哪个物理键 + 要不要 Shift」，
// 与用户手动敲键逐字节等价。布局里打不出来的字符（中文等）扫描码表达不了，调用方必须
// 退回 KEYEVENTF_UNICODE —— 这也是这个函数返回 false 的唯一含义。

#ifndef NYCDESK_UNLOCK_TYPE_KEYS_WIN_HPP_
#define NYCDESK_UNLOCK_TYPE_KEYS_WIN_HPP_

#include <cstdint>
#include <string_view>
#include <vector>

namespace nycdesk {
namespace unlock {

// 一次击键：Set-1 扫描码 + 是否需要 Shift 组合。
struct KeyStroke {
  std::uint16_t scan;
  bool shift;
};

// `layout` 是 HKL（用 void* 传，避免这个头把 windows.h 带进纯逻辑层）。
// 返回 false = 这段文本里有布局打不出来的字符，调用方应整段改走 UNICODE 通道。
bool PlanScancodeStrokes(std::wstring_view wide, void* layout, std::vector<KeyStroke>* out);

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_TYPE_KEYS_WIN_HPP_
