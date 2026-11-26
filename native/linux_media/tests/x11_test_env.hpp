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

namespace nycdesk {
namespace linux_media {
namespace x11_test {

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

}  // namespace x11_test
}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_TESTS_X11_TEST_ENV_HPP_
