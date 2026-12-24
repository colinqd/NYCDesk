// X11 用例的公共夹具：显示前提、画已知图案、模拟双屏。
//
// 三条纪律都写在这里，免得每个用例各写一遍：
//   1. **没有 X 就显式跳过**，并打印原因。X 依赖不该让 ctest 在任何机器上红，但也不许
//      悄悄当成「跑过」——所以 run-ci.sh 会设 NYCDESK_REQUIRE_X11=1，那时跳过直接算失败，
//      CI 里的 Xvfb 起不来就不会被读成绿。
//   2. **图案是几何可判的**：四象限四色，x 方向与 y 方向各有对比，所以行翻转、列翻转、
//      通道顺序错都能被像素断言抓出来（只断言「不是全黑」抓不到这些）。
//   3. **夹具改过的 X 状态必须还原**：SetMonitor 出来的假屏在析构里删掉，
//      否则同一台 X server 上后续用例会看到两套屏。
//
// 与 x11_capture.hpp 同一个理由，本头文件不 include <X11/Xlib.h>：Xlib 的宏（`None`/`Bool`）
// 会把生成物里的 `MouseButton::None` 改写掉，X 类型只允许出现在 x11_test_env.cpp 里。

#ifndef NYCDESK_LINUX_MEDIA_TESTS_X11_TEST_ENV_HPP_
#define NYCDESK_LINUX_MEDIA_TESTS_X11_TEST_ENV_HPP_

#include <memory>
#include <string>

// Xlib 的 Display 就是 `struct _XDisplay`（本头不 include Xlib，只做前置声明）。
struct _XDisplay;

namespace nycdesk {
namespace linux_media {
namespace x11_test {

// 连上 X 后立刻关掉底层 fd：下一条 X 请求会触发 Xlib 的 IO 错误处理器。
// 只用于验证 XioGuard 覆盖（NYCD-352 F-08）；返回的句柄不要 XCloseDisplay。
::_XDisplay* OpenDisplayWithDeadFd();

struct ScreenSize {
  unsigned width{0};
  unsigned height{0};
};

// 没有 X 时返回 false：调用方立刻 return，用例名仍然会出现在 -V 输出里。
bool RequireDisplay(const char* suite);

// 当前根窗口（X screen）的像素尺寸；X 不可用时返回 0×0。
ScreenSize QueryScreenSize();

// 画四色象限的 override-redirect 窗口。override_redirect 是为了在没有窗口管理器时
// 也能拿到确定的位置（有 WM 时普通窗口会被重新摆放，图案就漂了）。
class PatternWindow {
 public:
  PatternWindow(int x, int y, unsigned width, unsigned height, unsigned long top_left,
                unsigned long top_right, unsigned long bottom_left, unsigned long bottom_right);
  ~PatternWindow();

  PatternWindow(const PatternWindow&) = delete;
  PatternWindow& operator=(const PatternWindow&) = delete;

  bool ok() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// 这个 keycode 现在是不是「没有任何 keysym」。文本注入借空闲 keycode 打完必须还原，
// 断言的正是还原这件事：留着映射等于悄悄改了用户的键盘布局。
bool KeycodeIsUnmapped(unsigned keycode);

// 指针在根坐标里的当前位置（XQueryPointer）。注入类断言必须问服务端「光标现在在哪」，
// 而不是相信 XTestFakeMotionEvent 的返回值。
void PointerPosition(int* root_x, int* root_y);

// 接收输入事件的窗口：把「注入」这件事验到 X 服务端的**投递结果**上。
//
// 为什么不能只断言 `XTestFake* 返回非 0`：那只是「请求被服务端收下」，与「目标窗口真的
// 收到一个 button 4」是两件事。本仓库在这条上踩过坑（注入计数正常、目标窗口零 keydown），
// 所以这里的断言口径是：窗口拿到的事件、以及 XLookupString 解出的**字符**。
class EventWindow {
 public:
  EventWindow(unsigned width, unsigned height);
  ~EventWindow();

  EventWindow(const EventWindow&) = delete;
  EventWindow& operator=(const EventWindow&) = delete;

  bool ok() const;

  // 让窗口拿到键盘焦点并把指针挪到窗口中心（Xvfb 没有窗口管理器，焦点必须显式要）。
  void FocusAndCenter();

  // 等一个指定按钮的 ButtonPress；超时返回 false。滚轮的 4/5/6/7 也走这条。
  bool WaitForButtonPress(int button, int timeout_ms);

  // 等一个 KeyPress：把 X 的 keycode 抄进 *keycode，把 XLookupString 解出的文本抄进 text。
  // 文本为空（这个 keycode 在当前 keymap 下不产生字符）时 text 是空串。
  bool WaitForKeyPress(unsigned* keycode, char* text, std::size_t capacity, int timeout_ms);

  // X 服务端视角：这个 keycode 当前是否处于按下状态（XQueryKeymap）。
  bool KeyIsDown(unsigned keycode);

  unsigned width() const;
  unsigned height() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// 用 RandR 1.5 的 SetMonitor 把一块根窗口切成左右两块「屏」，模拟真实双屏布局。
//
// 为什么能这样模拟：SetMonitor 是 RandR 扩展在 X server 核心里的功能，不依赖驱动/DRI，
// Xvfb 也支持。一块 setmonitor 声明了某个 output 之后，服务端就不再为那个 output
// 自动生成 monitor，所以表里恰好是这两块，不会多出一块覆盖整屏的合成 monitor。
class TwoMonitorFixture {
 public:
  // primary_on_right=true 时故意让**右侧**那块当主屏 —— 这正是 X11 与 Windows 的语义差异所在
  // （X 根坐标从 0,0 起，主屏可以在 (640,0)），平移逻辑只有在这种布局下才被真的考到。
  TwoMonitorFixture(unsigned screen_width, unsigned screen_height, bool primary_on_right);
  ~TwoMonitorFixture();

  TwoMonitorFixture(const TwoMonitorFixture&) = delete;
  TwoMonitorFixture& operator=(const TwoMonitorFixture&) = delete;

  bool ok() const;
  unsigned half() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// 作用域内改一个环境变量，出作用域自动还原。
//
// 为什么必须有：负向用例（没有 DISPLAY 时必须返回 IoError / 空屏表）要「真的不可用」，
// 于是先 unsetenv 再断言。手写的「保存 → 改 → 恢复」在断言失败提前 return 时就不会执行，
// 之后的用例全部跑在一个没有 DISPLAY 的进程里，失败信息指向完全无关的地方。
// value 为 nullptr 表示删除该变量。
class ScopedEnv {
 public:
  ScopedEnv(const char* name, const char* value = nullptr);
  ~ScopedEnv();
  ScopedEnv(const ScopedEnv&) = delete;
  ScopedEnv& operator=(const ScopedEnv&) = delete;

 private:
  std::string name_;
  std::string saved_;
  bool had_value_{false};
};

}  // namespace x11_test
}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_TESTS_X11_TEST_ENV_HPP_
