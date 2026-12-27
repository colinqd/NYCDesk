#ifndef RUNNER_RENDER_HEALTH_PROBE_H_
#define RUNNER_RENDER_HEALTH_PROBE_H_

#include <windows.h>

#include "nycdesk/common/render_fallback.hpp"

// 首帧「到底有没有呈现」的取样（NYCD-262）。判据在 native/common/render_fallback.hpp
// 与 window_region_verdict.hpp（纯逻辑、有单测），这里只做像素采集。
//
// 为什么必须从**屏幕**取：Flutter 的内容经 ANGLE→D3D11→DWM 合成。内容没进 DWM 时，
// 窗口自己的 DC 读到的是一片空白，而屏幕 DC 才是用户眼睛看到的那一层 —— 判据要对着
// 用户看到的东西说话，不然「进程在、引擎在栅格化」会被当成正常。
//
// 为什么要第二条 PrintWindow 腿：两条腿对同一块客户区给出不同结论，本身就是归因；
//   screen=Blank & printwindow=Content → 内容已经在 DWM 的窗口合成树里，只是没上屏；
//   screen=Blank & printwindow=Blank   → 内容根本没进 DWM（合成/呈现路径问题）。
// 这两种情况的修法不同，只测一条腿分不开（NYCD-243 的四路对比给的就是这个教训）。
// 另外 PrintWindow 腿还承担**否决**：它判 Blank 而屏幕腿因边线/残影判 Content 时，
// 按 Blank 降级（NYCD-435；合成规则见 render_fallback.hpp 的 CombineRenderHealthVerdicts）。
namespace nycdesk {
namespace platform {

enum class HealthCaptureLeg {
  kScreen = 0,
  kPrintWindow = 1,
};

struct WindowHealthSample {
  bool captured = false;
  int width = 0;   ///< 采样区域的像素尺寸（客户区，不是窗口外框）
  int height = 0;
  RegionSample sample;
  /// 客户区中心是不是我们自己的窗口（或其子窗口）。false = 被别的窗口盖住，
  /// 这一轮抓到的像素不是我们的，不能当证据（见 ShouldSkipHealthRound）。
  bool exposed = true;
  // 采集本身失败的 Win32 错误码（0 = 没失败）。诊断时先看这个，再看 verdict。
  DWORD error = 0;
};

/// 抓一次窗口客户区的像素并算 RegionSample。窗口被别的窗口挡住时屏幕腿读到的是别人的
/// 像素，所以调用方必须先置顶（见 WindowRaiseGuard）。
WindowHealthSample SampleWindowHealth(HWND window, HealthCaptureLeg leg);

/// 采样前把窗口临时抬到最前、并 DwmFlush 一次；析构时还原。
/// 用 HWND_TOPMOST 而不是 SetForegroundWindow：后者被前台锁挡住（后台进程调不动），
/// 实测会安静地失败，然后我们就把别的窗口的像素当成了自己的。
class WindowRaiseGuard {
 public:
  explicit WindowRaiseGuard(HWND window);
  ~WindowRaiseGuard();
  WindowRaiseGuard(const WindowRaiseGuard&) = delete;
  WindowRaiseGuard& operator=(const WindowRaiseGuard&) = delete;

  // 窗口本来就在最前时不做任何事（不打扰用户、也不改 Z 序）。
  bool raised() const { return raised_; }

 private:
  HWND window_ = nullptr;
  bool raised_ = false;
};

}  // namespace platform
}  // namespace nycdesk

#endif  // RUNNER_RENDER_HEALTH_PROBE_H_
