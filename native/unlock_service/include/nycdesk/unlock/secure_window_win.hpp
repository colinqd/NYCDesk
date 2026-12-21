// 安全桌面上的窗口定位：LogonUI 的登录窗口、它的子窗口树、整屏窗口。
//
// 为什么单独一个 TU：**共享助手**（采集）与**注入助手**（解锁）都需要这套东西，而它们是
// 两个进程、两个 TU。2026-12-21 窗口 7f 的教训就是「同一件事写了两份，只改了一份」——
// 采集路径改成了 PrintWindow(LogonUI)，截图路径还在直接调 DDA，于是 `unlock_typed shot=-`。
//
// 这里只做「找窗口 / 描述窗口」，不写日志：两个助手的日志通道不同（各自的 LogHelper），
// 由调用方决定怎么落。

#ifndef NYCDESK_UNLOCK_SECURE_WINDOW_WIN_HPP_
#define NYCDESK_UNLOCK_SECURE_WINDOW_WIN_HPP_

#include <windows.h>

#include <cstddef>
#include <string>
#include <vector>

namespace nycdesk {
namespace unlock {

// 类名里带 `logonui`（大小写不敏感）的可见顶层窗口 —— 登录界面就是它画的。
//
// 为什么必须按类名找而不是「任意整屏窗口」：安全桌面上第一个整屏窗口不一定是登录界面，
// 抓错窗口 PrintWindow 出来还是黑的（2026-12-21 窗口 7f 之前就是这么失效的）。
HWND FindLogonUIWindow();

// 当前线程桌面上盖住整屏的可见窗口（LogonUI 找不到时的兜底）。
HWND FindFullScreenWindow(int screen_w, int screen_h);

// 一个窗口的静态描述（枚举结果）。
struct WindowInfo {
  std::string class_name;
  long left{0};
  long top{0};
  long width{0};
  long height{0};
  bool visible{false};
};

// 把 LogonUI 窗口的子窗口树描述成一行一条：`class=<cls> rect=x,y,w,h visible=<0|1>`。
//
// 为什么需要：LogonUI 的密码框是 **DirectUI 自绘**，不是标准 Edit/IsPassword 控件，
// UIA 三级搜索必然全不命中（现场 `口令框回读 len=0 verdict=unknown`）。这张表是定位
// 密码框、决定点哪里的唯一依据。
std::vector<std::string> DescribeLogonUIChildren(HWND parent, std::size_t max_lines);

// 枚举子窗口（结构化版本，供选择逻辑用）。
std::vector<WindowInfo> EnumerateChildWindows(HWND parent, std::size_t max_windows);

// 枚举当前线程桌面的**顶层**窗口。
//
// 为什么还要这一条：2026-12-21 窗口 7g 实测 `logonui_window found=1` 但子窗口一条都没出 ——
// 登录界面的密码框可能是**独立顶层窗口**（XAML 岛），不是 LogonUI 窗口的子窗口。
std::vector<WindowInfo> EnumerateTopLevelWindows(std::size_t max_windows);

// 从候选里挑「最像密码框」的那一个，返回下标；-1 = 没有可用候选。
//
// 判据（不依赖 UIA，也不依赖 IsPassword —— 那是 DirectUI 自绘，根本不会设）：
// 可见、宽度够、高度像单行输入框、竖直位置在屏幕中段。纯函数，单测能钉住。
int ChooseCredentialBox(const WindowInfo* windows, std::size_t count, long screen_height) noexcept;

// 一行一条的格式化（`class=<cls> rect=x,y,w,h visible=<0|1>`）。
std::string DescribeWindow(const WindowInfo& window);

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_SECURE_WINDOW_WIN_HPP_
