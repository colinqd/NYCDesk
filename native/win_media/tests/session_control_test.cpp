// 隐私遮罩的**真窗口**契约单测（MSVC ctest，suite: session_control_win）。
//
// 为什么这条必须在真桌面上跑：它是这个功能唯一能让「本机黑、远端正常」同时成立的东西，
// 而以下每一条都只有 Win32 能回答：
//   * 窗口有没有真的显示出来（ShowWindow 的返回值不代表可见性）；
//   * 是不是置顶、是不是**对点击透明**（WS_EX_TRANSPARENT）——
//     少了这条，隐私屏一开就等于把自己的远程控制关掉：本机什么都看不见，
//     注入的鼠标却全打在遮罩上；
//   * WDA_EXCLUDEFROMCAPTURE 到底有没有设上 —— 设不上时后端必须报降级，
//     而不是回一句「开好了」然后让远端也黑。
//
// 绝不调用 LockScreen()：那会真的把跑着 CI 的这台机器锁掉，用例自己就没法收尾了。
// 锁屏的分派链在 MinGW 侧用假后端验（tests/native/session_control_test.cpp 与
// peer_session_test.cpp），这里只验真窗口这一半。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdint>
#include <vector>

#include "nycdesk/session/session_control.hpp"
#include "session_control_win.hpp"
#include "win_test_support.hpp"

namespace {

// 遮罩窗口的类名在实现里是常量，测试按它取窗口句柄（黑盒：不依赖任何内部结构）。
constexpr wchar_t kOverlayClass[] = L"NYCDeskPrivacyOverlayWindow";

HWND FindOverlay() { return FindWindowW(kOverlayClass, nullptr); }

// 遮罩窗口自己画出来的内容是不是纯黑（PrintWindow 走 WM_PRINT/WM_PAINT，与桌面捕获
// 无关，所以即使窗口被 WDA 排除也读得到它真实的像素）。
//
// 为什么需要这一条：WDA_EXCLUDEFROMCAPTURE 生效之后，**任何**屏幕截图看到的都是
// 排除掉遮罩的桌面 —— 也就是说「截一张图证明本机黑了」在原理上不可能。能证明的只有
// 两件事：窗口覆盖整块屏且置顶（上面的断言），以及它自己画出来是全黑（这一条）。
double OverlayMeanLuma(HWND hwnd) {
  RECT rect{};
  if (GetWindowRect(hwnd, &rect) == FALSE) return -1.0;
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  if (width <= 0 || height <= 0) return -1.0;

  HDC window_dc = GetWindowDC(hwnd);
  if (window_dc == nullptr) return -1.0;
  HDC memory_dc = CreateCompatibleDC(window_dc);
  HBITMAP bitmap = CreateCompatibleBitmap(window_dc, width, height);
  HGDIOBJ previous = SelectObject(memory_dc, bitmap);
  const BOOL printed = PrintWindow(hwnd, memory_dc, 0);

  double luma = -1.0;
  if (printed != FALSE) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;  // 自上而下
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
    if (GetDIBits(memory_dc, bitmap, 0, static_cast<UINT>(height), pixels.data(), &info,
                  DIB_RGB_COLORS) != 0) {
      double sum = 0.0;
      std::size_t count = 0;
      for (std::size_t index = 0; index + 3 < pixels.size(); index += 4 * 97) {
        const double b = pixels[index];
        const double g = pixels[index + 1];
        const double r = pixels[index + 2];
        sum += 0.114 * b + 0.587 * g + 0.299 * r;
        ++count;
      }
      luma = count == 0 ? -1.0 : sum / static_cast<double>(count);
    }
  }
  SelectObject(memory_dc, previous);
  DeleteObject(bitmap);
  DeleteDC(memory_dc);
  ReleaseDC(hwnd, window_dc);
  return luma;
}

}  // namespace

int main() {
  auto* control = nycdesk::platform::WindowSessionControl();
  EXPECT(control != nullptr);
  if (control == nullptr) {
    // ---- 会话锁状态观察（schema_rev 13） ----
  //
  // 这里同样**不调用 LockScreen()**（理由见文件头）：锁住跑用例的机器，用例自己就收不了尾。
  // 要钉住的是这条通道的四件事：
  //   * 真通知/轮询**建得起来**（WatchLockState 回 Ok，而回 Ok 的充要条件是初始状态查到了）；
  //   * 初始状态是**查出来的真话**：这台机器此刻没锁 → false，不等通知；
  //   * Unwatch 之后一个周期（500ms 轮询）内不许再有回调 —— 会话结束时漏掉这条就是
  //     回调一个已经销毁的监视器（偶发崩溃，只在锁屏那一刻爆发）；
  //   * 重复 Unwatch 无害（会话收尾与析构可能各走一次）。
  {
    std::atomic<int> reports{0};
    std::atomic<int> last_locked{-1};
    const nycdesk::Status watching = control->WatchLockState([&](bool locked) {
      last_locked.store(locked ? 1 : 0);
      reports.fetch_add(1);
    });
    EXPECT(nycdesk::IsOk(watching));
    EXPECT(last_locked.load() == 0);  // 跑用例的人正坐在这台机器前
    std::printf("  lock_state_watch source=%s\n",
                control->LockStateWatchPolls() ? "poll" : "notification");

    const int before = reports.load();
    control->UnwatchLockState();
    Sleep(700);
    EXPECT(reports.load() == before);
    EXPECT(!control->LockStateWatchPolls());
    control->UnwatchLockState();  // 幂等
    EXPECT(reports.load() == before);
  }

  return win_test::Finish("session_control_win");
  }

  // ---- 开启 ----
  nycdesk::session::PrivacyScreenResult result{};
  const nycdesk::Status enabled = control->SetPrivacyScreen(true, &result);
  EXPECT(nycdesk::IsOk(enabled));

  const HWND overlay = FindOverlay();
  EXPECT(overlay != nullptr);
  if (overlay != nullptr) {
    EXPECT(IsWindowVisible(overlay) != FALSE);
    const LONG_PTR ex_style = GetWindowLongPtrW(overlay, GWL_EXSTYLE);
    // 置顶：遮罩必须盖住后来打开的应用窗口。
    EXPECT((ex_style & WS_EX_TOPMOST) != 0);
    // 点击穿透：这是「远程控制照常可用」的前提，不是外观。
    EXPECT((ex_style & WS_EX_TRANSPARENT) != 0);
    // 不抢前台：键盘注入仍要落到用户正在用的应用里。
    EXPECT((ex_style & WS_EX_NOACTIVATE) != 0);
    EXPECT(GetForegroundWindow() != overlay);

    // 窗口必须覆盖整块虚拟桌面，而不是主屏一块。
    RECT rect{};
    EXPECT(GetWindowRect(overlay, &rect) != FALSE);
    const int virtual_width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int virtual_height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    EXPECT((rect.right - rect.left) >= virtual_width);
    EXPECT((rect.bottom - rect.top) >= virtual_height);

    // 窗口画出来必须是黑的：遮罩的用途就是「本机看不见内容」。
    // 阈值取 8：纯黑是 0，抗锯齿的暗色文字会把采样均值推到 1~2，8 足够区分
    // 「黑色遮罩」与「真实桌面」（实测桌面约 240）。
    const double overlay_luma = OverlayMeanLuma(overlay);
    std::printf("overlay_content_mean_luma=%.2f\n", overlay_luma);
    EXPECT(overlay_luma >= 0.0);
    EXPECT(overlay_luma <= 8.0);

    // 捕获排除位：后端说 Applied 就必须真设上了；说 Degraded 就必须没设上。
    // 这一条防的是「报成功但远端一样黑」——那是本功能唯一的假绿形态。
    DWORD affinity = 0;
    const bool queried = GetWindowDisplayAffinity(overlay, &affinity) != FALSE;
    EXPECT(queried);
    if (queried) {
      const bool excluded = affinity == WDA_EXCLUDEFROMCAPTURE;
      EXPECT(result.outcome == nycdesk::session::PrivacyScreenOutcome::Applied ? excluded : true);
      EXPECT(result.outcome == nycdesk::session::PrivacyScreenOutcome::Degraded ? !excluded : true);
    }
  }

  // ---- 幂等：再开一次不该叠出第二个窗口，也不该失败 ----
  nycdesk::session::PrivacyScreenResult again{};
  EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(true, &again)));
  EXPECT(FindWindowExW(nullptr, overlay, kOverlayClass, nullptr) == nullptr);

  // ---- 关闭 ----
  nycdesk::session::PrivacyScreenResult hidden{};
  EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(false, &hidden)));
  const HWND after = FindOverlay();
  if (after != nullptr) {
    EXPECT(IsWindowVisible(after) == FALSE);
  }

  // ---- 关闭后再开一次：窗口复用，不重建（重建会让本机屏幕闪一下） ----
  nycdesk::session::PrivacyScreenResult reopened{};
  EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(true, &reopened)));
  const HWND same_window = FindOverlay();
  EXPECT(same_window == overlay);
  if (same_window != nullptr) {
    EXPECT(IsWindowVisible(same_window) != FALSE);
  }
  // 用例收尾必须把遮罩撤掉：留在屏幕上的黑窗会盖住跑用例的人的工作站。
  nycdesk::session::PrivacyScreenResult cleanup{};
  EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(false, &cleanup)));
  if (same_window != nullptr) {
    EXPECT(IsWindowVisible(same_window) == FALSE);
  }

  return win_test::Finish("session_control_win");
}
