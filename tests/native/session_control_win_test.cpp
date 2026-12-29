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
//
// 通过条件（2026-12-03 重写）：**不依赖有人在机器前**。
// 锁状态那一块原来的断言是「初始状态必须是 false」，注释写着「跑用例的人正坐在这台机器前」——
// 那是拿操作者的环境当通过条件：谁锁了屏、谁远程登录、谁在跑 CI，结果就变。现在改成
// 两段独立观测的对账：先向 shell 问「用户是不是在场」（ObserveAmbientLock，不碰被测的
// WTS 会话标志），再要求 watch 回报的初始值与它一致。锁屏时两者都是「锁着」、解锁时都是
// 「没锁」，两种都过。独立观测在这台机器上给不出确定结论时（全屏应用、演示设置、屏保、
// 查询失败）以 77 退出 = SKIP 并打印原因，不默默通过：「不知道真实状态」被当成「没锁」，
// 正是这条用例此前假红的来源。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>
#include <shlobj_core.h>

#include <atomic>
#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/session/session_control.hpp"
#include "gdi_fixture.hpp"
#include "session_control_win.hpp"
#include "win_test_support.hpp"

namespace {

// 遮罩窗口的类名在实现里是常量，测试按它取窗口句柄（黑盒：不依赖任何内部结构）。
constexpr wchar_t kOverlayClass[] = L"NYCDeskPrivacyOverlayWindow";

// 本机给不出独立判据时的退出码。ctest 靠 add_test 同一个名字上的 SKIP_RETURN_CODE 把它
// 认成 Skipped（与 inject_gate 同一套约定）；退出 0 的话「没判」会被显示成 Passed，
// 那正是这条用例原来那种「绿但没验」。
constexpr int kSkipExitCode = 77;

// 只找**本进程**的遮罩窗口：用户正在跑的宿主也持有一个同类的隐藏遮罩窗口，
// 按类名搜整个桌面会把它当成自己的（326 现场：幂等断言因此假红）。
HWND FindOverlayInProcess(HWND after = nullptr) {
  const DWORD self = GetCurrentProcessId();
  for (HWND hwnd = FindWindowExW(nullptr, after, kOverlayClass, nullptr); hwnd != nullptr;
       hwnd = FindWindowExW(nullptr, hwnd, kOverlayClass, nullptr)) {
    DWORD owner = 0;
    GetWindowThreadProcessId(hwnd, &owner);
    if (owner == self) {
      return hwnd;
    }
  }
  return nullptr;
}

HWND FindOverlay() { return FindOverlayInProcess(); }

// 遮罩窗口自己画出来的内容是不是纯黑（PrintWindow 走 WM_PRINT/WM_PAINT，与桌面捕获
// 无关，所以即使窗口被 WDA 排除也读得到它真实的像素）。
//
// 为什么需要这一条：WDA_EXCLUDEFROMCAPTURE 生效之后，**任何**屏幕截图看到的都是
// 排除掉遮罩的桌面 —— 也就是说「截一张图证明本机黑了」在原理上不可能。能证明的只有
// 两件事：窗口覆盖整块屏且置顶（上面的断言），以及它自己画出来是全黑（这一条）。
//
// 为什么要连同 max_luma / nonblack 一起量：只断言「均值 <= 8」分不出「纯黑」与
// 「黑底上一行暗色提示文字」—— 旧实现画 RGB(96,96,96) 的提示语同样满足均值 <= 8，
// 于是「去掉提示文字」在旧断言下是绿的。逐像素扫描才能把这两件事分开。
struct OverlayPixels {
  double mean_luma = -1.0;
  double max_luma = -1.0;
  std::size_t nonblack = 0;
};

OverlayPixels ReadOverlayPixels(HWND hwnd) {
  OverlayPixels stats{};
  RECT rect{};
  if (GetWindowRect(hwnd, &rect) == FALSE) return stats;
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  if (width <= 0 || height <= 0) return stats;

  HDC window_dc = GetWindowDC(hwnd);
  if (window_dc == nullptr) return stats;
  HDC memory_dc = CreateCompatibleDC(window_dc);
  HBITMAP bitmap = CreateCompatibleBitmap(window_dc, width, height);
  HGDIOBJ previous = SelectObject(memory_dc, bitmap);
  const BOOL printed = PrintWindow(hwnd, memory_dc, 0);
  if (printed != FALSE) {
    BITMAPINFO info = nycdesk::test_support::TopDownBgraInfo(width, height);
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
    if (GetDIBits(memory_dc, bitmap, 0, static_cast<UINT>(height), pixels.data(), &info,
                  DIB_RGB_COLORS) != 0) {
      double sum = 0.0;
      double max_luma = 0.0;
      std::size_t count = 0;
      std::size_t nonblack = 0;
      for (std::size_t index = 0; index + 3 < pixels.size(); index += 4) {
        const std::uint8_t b = pixels[index];
        const std::uint8_t g = pixels[index + 1];
        const std::uint8_t r = pixels[index + 2];
        const double luma = 0.114 * b + 0.587 * g + 0.299 * r;
        sum += luma;
        if (luma > max_luma) {
          max_luma = luma;
        }
        if (b != 0 || g != 0 || r != 0) {
          ++nonblack;
        }
        ++count;
      }
      if (count != 0) {
        stats.mean_luma = sum / static_cast<double>(count);
        stats.max_luma = max_luma;
        stats.nonblack = nonblack;
      }
    }
  }
  SelectObject(memory_dc, previous);
  DeleteObject(bitmap);
  DeleteDC(memory_dc);
  ReleaseDC(hwnd, window_dc);
  return stats;
}

// 纯黑 = 每个像素 RGB 全 0（均值、最大亮度、非黑像素数三条一起判）。
// 任一像素不是纯黑（包括旧默认文案那行 RGB(96,96,96) 的字）都会让它变红。
void ExpectPureBlack(HWND hwnd, const char* label) {
  const OverlayPixels pixels = ReadOverlayPixels(hwnd);
  std::printf("overlay_content_mean_luma=%.2f max=%.2f nonblack=%zu label=%s\n",
              pixels.mean_luma, pixels.max_luma, pixels.nonblack, label);
  EXPECT(pixels.mean_luma >= 0.0);
  EXPECT(pixels.mean_luma == 0.0);
  EXPECT(pixels.max_luma == 0.0);
  EXPECT(pixels.nonblack == 0);
}

// ---- 当前会话锁状态的**独立**观测 ----
//
// 为什么不能拿 WTSQuerySessionInformation 来对账：那正是被测通道查的东西
// （session_control_win.cpp 的 QuerySessionLocked 读 WTSInfoEx 的 SessionFlags）。
// 同一条查询既当答案又当判据，等于让被测对象给自己出题 —— 查询错了两边一起错，用例照样绿。
//
// 也不能用 OpenInputDesktop：2026-12-03 在本机（Win11 26100，已锁屏）实测，锁着的时候它
// 照样回一张名为 "Default"、能枚举出资源管理器 237 个窗口的桌面，名字与调用方所在桌面相同
// —— 「输入桌面不是我的桌面」这条判据在这台机器上恒为假，按它写断言等于恒判「没锁」。
// 锁着时真正的证据是前台窗口属于锁屏应用（LockApp.exe，类 Windows.UI.Core.CoreWindow），
// 那是现象，不是查询接口，所以只用来交叉确认，不作为断言来源。
//
// 这里用文档化的 shell 查询：SHQueryUserNotificationState。它的 QUNS_NOT_PRESENT 正是
// 「屏保在跑、机器锁着，或者显示着一张非活动桌面」，而 QUNS_ACCEPTS_NOTIFICATIONS 是
// 「用户在场、正常接受通知」。两条都与 WTS 会话标志不共享任何一次查询。
//
// 其余各档（全屏应用、演示设置、登录后第一小时的静默期、商店应用全屏、屏保）都**不能**
// 推出锁状态，一律报「判不出来」，由调用方 SKIP —— 把「不知道」折算成「没锁」正是这条
// 用例此前假红的来源。
enum class AmbientLock { kLocked, kUnlocked };

bool ObserveAmbientLock(AmbientLock* ambient, const char** reason) {
  QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
  const HRESULT hr = SHQueryUserNotificationState(&state);
  if (FAILED(hr)) {
    *reason = "SHQueryUserNotificationState 调用失败";
    return false;
  }
  if (state == QUNS_ACCEPTS_NOTIFICATIONS) {
    *ambient = AmbientLock::kUnlocked;
    return true;
  }
  if (state == QUNS_NOT_PRESENT) {
    // 屏保与锁屏落在同一档，而屏保并不改变会话锁状态：这时不能拿它当「锁着」。
    BOOL screensaver = FALSE;
    if (SystemParametersInfoW(SPI_GETSCREENSAVERRUNNING, 0, &screensaver, 0) != FALSE &&
        screensaver != FALSE) {
      *reason = "屏幕保护程序在跑，它不改变会话锁状态";
      return false;
    }
    *ambient = AmbientLock::kLocked;
    return true;
  }
  *reason = "桌面被全屏应用、演示设置或静默期占着，推不出锁状态";
  return false;
}

// 16x9 纯红 PNG（77 字节）：WIC 解码后按比例铺满 16:9 屏幕，采样亮度应明显高于黑色遮罩。
// 用例结束即删，不在用户机器上留文件。
std::string WriteTinyRedPng() {
  static const unsigned char kPng[] = {
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44,
      0x52, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x09, 0x08, 0x02, 0x00, 0x00, 0x00, 0xb4,
      0x48, 0x3b, 0x65, 0x00, 0x00, 0x00, 0x14, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0xf8,
      0xcf, 0xc0, 0x40, 0x12, 0x62, 0x18, 0xd5, 0x30, 0x28, 0x34, 0x00, 0x00, 0x24, 0x65, 0x8f,
      0x71, 0x5b, 0x43, 0x47, 0xcf, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42,
      0x60, 0x82};
  char temp[MAX_PATH] = {0};
  const DWORD length = GetTempPathA(MAX_PATH, temp);
  if (length == 0) {
    return std::string();
  }
  const std::string path = std::string(temp) + "nycdesk-privacy-test-" +
                           std::to_string(static_cast<unsigned long>(GetCurrentProcessId())) +
                           ".png";
  FILE* file = nullptr;
  if (fopen_s(&file, path.c_str(), "wb") != 0 || file == nullptr) {
    return std::string();
  }
  const std::size_t written = fwrite(kPng, 1, sizeof(kPng), file);
  fclose(file);
  return written == sizeof(kPng) ? path : std::string();
}

// 会话锁状态观察（schema_rev 13）：返回 0 = 已对账，kSkipExitCode = 本机无法独立观测。
// 单独抽出来是为了「锁状态判不出来」只跳过这一块，不连带跳过隐私屏断言。
int CheckLockState(nycdesk::session::SessionControlBackend* control) {
  // ---- 会话锁状态观察（schema_rev 13） ----
  //
  // 这里同样**不调用 LockScreen()**（理由见文件头）：锁住跑用例的机器，用例自己就收不了尾。
  // 要钉住的是这条通道的四件事：
  //   * 真通知/轮询**建得起来**（WatchLockState 回 Ok，而回 Ok 的充要条件是初始状态查到了）；
  //   * 初始状态是**查出来的真话**：与独立观测到的锁状态一致，且不等通知就来了；
  //   * Unwatch 之后一个周期（500ms 轮询）内不许再有回调 —— 会话结束时漏掉这条就是
  //     回调一个已经销毁的监视器（偶发崩溃，只在锁屏那一刻爆发）；
  //   * 重复 Unwatch 无害（会话收尾与析构可能各走一次）。
  //
  // 第一件先说清楚：**真实状态是什么**。查不出来就不该往下断言——否则「不知道」会被
  // 当成「没锁」，这条用例就又变回「谁锁了屏谁红」。SKIP 的退出码与 CMake 里
  // SKIP_RETURN_CODE 一致（见 native/win_media/CMakeLists.txt 的 session_control_win）。
  AmbientLock ambient = AmbientLock::kUnlocked;
  const char* observe_reason = "";
  if (!ObserveAmbientLock(&ambient, &observe_reason)) {
    std::printf("  SKIP: 本机无法独立观测会话锁状态（%s），本用例不据此判通过\n", observe_reason);
    return kSkipExitCode;
  }
  const bool ambient_locked = ambient == AmbientLock::kLocked;
  std::printf("  lock_state_ambient=%s\n", ambient_locked ? "locked" : "unlocked");

  {
    std::atomic<int> reports{0};
    std::atomic<int> last_locked{-1};
    const nycdesk::Status watching = control->WatchLockState([&](bool locked) {
      last_locked.store(locked ? 1 : 0);
      reports.fetch_add(1);
    });
    EXPECT(nycdesk::IsOk(watching));
    // 初始状态必须是**同步查到的**：WatchLockState 返回时回调已经跑过一遍，
    // 等到通知才有的值不算（通知只在变化时来）。
    EXPECT(reports.load() >= 1);
    // 对账：watch 回报的初始值必须与独立观测一致。锁屏是 true、解锁是 false，
    // 两边都过 —— 这条断言问的是「两个来源说同一件事吗」，不是「现在是几点钟」。
    EXPECT(last_locked.load() >= 0);
    std::printf("  lock_state_watch source=%s initial=%d\n",
                control->LockStateWatchPolls() ? "poll" : "notification", last_locked.load());

    // 复核一次：上面那次观测在 Watch 之前。若此刻结论已经变了，说明观测与查询正好卡在
    // 锁屏/解锁的那一刻，此时「初始值该等于哪一边」本身没有定义 —— 那是不知道，不是红。
    AmbientLock ambient_now = AmbientLock::kUnlocked;
    const char* now_reason = "";
    if (!(ObserveAmbientLock(&ambient_now, &now_reason) && ambient_now == ambient) &&
        win_test::Failures() == 0) {
      std::printf("  SKIP: watch 期间锁状态在变化（%s），初始值该等于哪一边没有定义\n",
                  now_reason);
      control->UnwatchLockState();
      return kSkipExitCode;
    }
    EXPECT((last_locked.load() == 1) == ambient_locked);

    const int before = reports.load();
    control->UnwatchLockState();
    // 一个轮询周期（500ms）以上：这段里只要再来一次回调，就是注销没摘干净。
    Sleep(700);
    EXPECT(reports.load() == before);
    EXPECT(!control->LockStateWatchPolls());
    control->UnwatchLockState();  // 幂等
    EXPECT(reports.load() == before);
  }

  return 0;
}

}  // namespace

int main() {
  auto* control = nycdesk::platform::WindowSessionControl();
  EXPECT(control != nullptr);
  // 前置守卫：拿到 nullptr 还继续往下走，第一次解引用就把用例崩成「崩溃」而不是
  // 「哪条契约坏了」，整段锁状态断言也会被跳过 —— 那正是它此前一直假绿的原因。
  if (control == nullptr) {
    return win_test::Finish("session_control_win");
  }

  // ---- 开启 ----
  nycdesk::session::PrivacyScreenResult result{};
  const nycdesk::Status enabled = control->SetPrivacyScreen(true, false, &result);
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

    // 默认画面必须是纯黑、无文字（用户 2026-12-29 口径：「隐私屏，屏幕上不需要任何提示」）。
    ExpectPureBlack(overlay, "default");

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

  // ---- schema_rev 38：禁用本地键鼠（钩子装/撤） ----
  // 装钩子会吞掉本机物理键鼠，所以装完立刻撤（只撤钩子，遮罩保留），不让测试进程
  // 长时间挡住跑用例的人。钩子装没装上以 result.input_blocked 为准。
  {
    nycdesk::session::PrivacyScreenResult blocked{};
    EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(true, true, &blocked)));
    EXPECT(blocked.input_blocked);
    nycdesk::session::PrivacyScreenResult unblocked{};
    EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(true, false, &unblocked)));
    EXPECT(!unblocked.input_blocked);
    if (overlay != nullptr) {
      EXPECT(IsWindowVisible(overlay) != FALSE);
    }
    // 再装一次，然后 enabled=false（即使请求里还带 block_input=true）必须把钩子一起撤掉。
    nycdesk::session::PrivacyScreenResult blocked_again{};
    EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(true, true, &blocked_again)));
    EXPECT(blocked_again.input_blocked);
    nycdesk::session::PrivacyScreenResult off{};
    EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(false, true, &off)));
    EXPECT(!off.input_blocked);
    if (overlay != nullptr) {
      EXPECT(IsWindowVisible(overlay) == FALSE);
    }
  }

  // ---- 幂等：再开一次不该叠出第二个窗口，也不该失败 ----
  nycdesk::session::PrivacyScreenResult again{};
  EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(true, false, &again)));
  EXPECT(FindOverlayInProcess(overlay) == nullptr);

  // ---- 关闭 ----
  nycdesk::session::PrivacyScreenResult hidden{};
  EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(false, false, &hidden)));
  const HWND after = FindOverlay();
  if (after != nullptr) {
    EXPECT(IsWindowVisible(after) == FALSE);
  }

  // ---- 关闭后再开一次：窗口复用，不重建（重建会让本机屏幕闪一下） ----
  nycdesk::session::PrivacyScreenResult reopened{};
  EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(true, false, &reopened)));
  const HWND same_window = FindOverlay();
  EXPECT(same_window == overlay);
  if (same_window != nullptr) {
    EXPECT(IsWindowVisible(same_window) != FALSE);
  }

  // ---- schema_rev 38：自定义隐私画面（文本 / 图片 / 加载失败回退） ----
  {
    nycdesk::session::PrivacyScreenContent text_content;
    text_content.text = "自定义隐私屏\nCustom privacy";
    control->SetPrivacyScreenContent(text_content);
    nycdesk::session::PrivacyScreenResult shown{};
    EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(true, false, &shown)));
    const HWND text_overlay = FindOverlay();
    if (text_overlay != nullptr) {
      const OverlayPixels text_pixels = ReadOverlayPixels(text_overlay);
      std::printf("overlay_text_mean_luma=%.2f max=%.2f nonblack=%zu\n", text_pixels.mean_luma,
                  text_pixels.max_luma, text_pixels.nonblack);
      // 自定义文本照旧绘制：均值仍落在暗色遮罩范围，同时必须有非黑像素
      // （正对照：证明上面的「纯黑」判据看得见画出来的字）。
      EXPECT(text_pixels.mean_luma >= 0.0 && text_pixels.mean_luma <= 8.0);
      EXPECT(text_pixels.max_luma > 0.0);
      EXPECT(text_pixels.nonblack > 0);
    }

    const std::string png_path = WriteTinyRedPng();
    EXPECT(!png_path.empty());
    nycdesk::session::PrivacyScreenContent image_content;
    image_content.image_path = png_path;
    control->SetPrivacyScreenContent(image_content);
    EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(true, false, &shown)));
    const HWND image_overlay = FindOverlay();
    if (image_overlay != nullptr) {
      const OverlayPixels image_pixels = ReadOverlayPixels(image_overlay);
      std::printf("overlay_image_mean_luma=%.2f\n", image_pixels.mean_luma);
      EXPECT(image_pixels.mean_luma > 40.0);
    }

    // 加载失败：不存在的路径 → 保持纯黑（无文字），不崩。
    nycdesk::session::PrivacyScreenContent bad_content;
    bad_content.image_path = png_path + ".missing";
    control->SetPrivacyScreenContent(bad_content);
    EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(true, false, &shown)));
    const HWND fallback_overlay = FindOverlay();
    if (fallback_overlay != nullptr) {
      ExpectPureBlack(fallback_overlay, "image_fallback");
    }

    control->SetPrivacyScreenContent(nycdesk::session::PrivacyScreenContent{});
    nycdesk::session::PrivacyScreenResult cleanup{};
    EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(false, false, &cleanup)));
    if (!png_path.empty()) {
      DeleteFileA(png_path.c_str());
    }
  }

  // 用例收尾必须把遮罩撤掉：留在屏幕上的黑窗会盖住跑用例的人的工作站。
  nycdesk::session::PrivacyScreenResult cleanup{};
  EXPECT(nycdesk::IsOk(control->SetPrivacyScreen(false, false, &cleanup)));
  if (same_window != nullptr) {
    EXPECT(IsWindowVisible(same_window) == FALSE);
  }

  const int lock_state = CheckLockState(control);
  if (win_test::Failures() != 0) {
    return win_test::Finish("session_control_win");
  }
  return lock_state == 0 ? win_test::Finish("session_control_win") : lock_state;
}
