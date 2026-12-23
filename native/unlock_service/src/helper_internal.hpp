// helper_win.cpp 内部共享声明：输入注入、安全桌面取帧、凭据面动作与日志/看门狗。
//
// 为什么单独一个头：helper_win.cpp 拆成两个 TU（helper_win.cpp 主流程 /
// helper_input_win.cpp 输入与凭据面动作）之后的内部契约，不属于公开接口。

#ifndef NYCDESK_UNLOCK_HELPER_INTERNAL_HPP_
#define NYCDESK_UNLOCK_HELPER_INTERNAL_HPP_

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/unlock/box_region.hpp"
#include "nycdesk/unlock/credential_stage.hpp"
#include "nycdesk/unlock/frame_stats.hpp"
#include "nycdesk/unlock/lock_share_reader_win.hpp"
#include "nycdesk/unlock/secure_capture.hpp"
#include "nycdesk/unlock/type_keys_win.hpp"

namespace nycdesk {
namespace unlock {
namespace helper_detail {

constexpr DWORD kUnlockWaitMs = 9000;
constexpr DWORD kUnlockPollMs = 200;
// 唤醒键之后等口令框出现的时间。切桌面是同步的，但锁屏界面把口令框画出来要一拍；
// 300ms 是「够它画完」与「不让用户多等」之间的折中，实测锁屏界面在 100ms 量级内响应。
constexpr DWORD kWakeSettleMs = 300;
// PrintWindow 的上限。它是 `SendMessage(WM_PRINT)`，目标窗口不处理消息就永不返回；
// 安全桌面上的 LogonUI 在切换/解锁过程中正好会这样。5s 是「慢机器也画得完」与
// 「卡住时尽快走别的路」之间的折中。
constexpr DWORD kPrintWindowTimeoutMs = 5000;
// 基线帧的最小标准差。与宿主侧 `capture_black` 的 `spread < 3.0` 同一口径：
// 低于它就是一帧纯黑（2026-12-22 实测黑帧 spread=2.09 / 1.53，好帧 27.33）。
constexpr double kBaselineMinSpread = 3.0;
// 切到安全桌面之后等它真的画出内容的上限。刚切过去时 PrintWindow 会返回黑帧，
// 而黑帧既不能当基线、也说明口令框还没画出来 —— 盲打就是白打。
constexpr DWORD kSecureDesktopRenderWaitMs = 8000;
constexpr DWORD kSecureDesktopRenderPollMs = 250;
// 硬看门狗的窗口：进入安全桌面之后超过这么久没有任何进度，就强制恢复桌面并退出。
// 10 秒的依据：助手最长的一段「合法静默」是等解锁那 9 秒（kUnlockWaitMs），而那段等待
// 现在每 2 秒打一行心跳，所以任何超过 10 秒的静默都只能是真卡住。
constexpr DWORD kStallWatchdogMs = 10000;
constexpr std::size_t kInputBatch = 32;
// 等安全桌面重新成为输入桌面的上限与轮询间隔。
// 锁屏瞬间输入桌面会来回切（Default → Winlogon → Default 幕布 → Winlogon），共享助手
// 掀幕布后系统切回 Winlogon 实测在 300ms 量级；4 秒是「慢机器也够」与「不让用户干等」
// 之间的折中。等不到就如实失败，不无限等。
constexpr DWORD kDesktopResyncWaitMs = 4000;
constexpr DWORD kDesktopResyncPollMs = 100;
// SendInput 撞上 win32=5 之后重试前的短退避：给系统把输入桌面切回 Winlogon 的时间。
constexpr DWORD kSendInputRetryDelayMs = 150;
// DESKTOP_ALL_ACCESS = STANDARD_RIGHTS_REQUIRED | 0x01FF。MinGW 的 winuser.h 不导出
// 这个名字；少了 SWITCHDESKTOP 时 SetThreadDesktop 仍成功但 SendInput 会 win32=5
// （inject_win.cpp 有同一处实测记录）。
constexpr DWORD kDesktopAllAccess = 0x000F01FFu;

// 退出码：服务据此映射成解锁结论。与 AckStatus 不同——这里只有「进程视角」的结果。
constexpr int kExitOk = 0;
constexpr int kExitRejected = 2;
constexpr int kExitNotLocked = 3;
constexpr int kExitUnavailable = 4;
constexpr int kExitInternal = 5;
// 锁着，但这一侧面拿不到安全桌面（OpenDesktop(Winlogon) / SwitchDesktop 失败）。
// 与 kExitNotLocked 分开：前者「不需要解锁」，后者「该解锁但我到不了那个桌面」。
constexpr int kExitSecureDesktopUnreachable = 6;

// 口令逐字符注入，字符之间留间隔：安全桌面上整串一次 SendInput 会丢字符。
constexpr DWORD kTypeCharIntervalMs = 40;

// 共享帧读取器：安全桌面上 DDA 独占、PrintWindow/BitBlt 全黑，所以「这一屏长什么样」
// 只能问共享助手（见 lock_share_reader_win.hpp 的理由）。令牌由服务在投放本进程时带过来。
extern LockShareFrameReader g_share_reader;

void LogHelper(int session_id, const std::string& text);
void StartStallWatchdog(int session_id, std::uint32_t stall_ms);

// `SendInput` 的返回值是**唯一**能区分「系统拒收」与「窗口忽略」的证据：
// 收下了但框里没字 = 目标窗口不认这条通道；一个都没收 = UIPI/桌面/BlockInput 挡在系统层。
// 所以每次注入都把 ret / GetLastError / 事件数一起带出来，不再只看 bool。
struct SendResult {
  UINT sent{0};
  UINT count{0};
  DWORD error{0};
};

bool SendInputs(INPUT* inputs, UINT count, SendResult* result = nullptr);
bool TapEnter(HDESK* desktop, int session_id, std::string* detail);
bool ClickScreenPoint(HDESK* desktop, int session_id, LONG x, LONG y, std::string* detail);
bool CredentialHasFocus(HWND credential);
bool ClickCredentialCenter(HWND window, HDESK* desktop, int session_id, std::string* detail);

enum class PrintWindowOutcome { kOk, kFailed, kTimeout };

PrintWindowOutcome PrintWindowBounded(HWND window, HDC dc, DWORD flags, DWORD timeout_ms,
                                      std::string* detail);
bool CaptureSecureDesktopFrame(std::vector<std::uint32_t>* out, std::uint32_t* out_width,
                               std::uint32_t* out_height, std::string* detail);
std::string DesktopNameOf(HANDLE desktop);
bool EnsureSecureInputDesktop(HDESK* desktop, int session_id, std::string* detail);
std::string DesktopOfWindow(HWND target);
HKL CredentialLayout(HWND credential);

// 口令框的像素探针：打字前后各采一帧，只比口令框那一块。
// 判据的意义见 BoxRegionChanged —— 它把「字符没进框」与「进了框但口令错」分开。
struct BoxProbe {
  std::vector<std::uint32_t> baseline;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  RECT box{};
  bool ready = false;
  double baseline_spread = 0.0;

  void Capture(HWND credential) {
    ready = credential != nullptr && ::GetWindowRect(credential, &box) != FALSE &&
            CaptureSecureDesktopFrame(&baseline, &width, &height, nullptr);
    if (!ready) {
      return;
    }
    // **纯黑帧不能当基线**：两张黑图比出来 `changed_px=0`，于是「字符没进框」与
    // 「我根本没采到画面」在日志里长得一模一样。2026-12-22 15:59 的
    // `landed=0 changed_px=0 probe=1` 就是这一类（那一帧 spread 只有 2.09）。
    // 判成不可用之后 `landed` 会如实报 `?`，而不是一个假的 0。
    const double spread = MeasureFrameSpread(baseline.data(), width, height, 4096);
    if (!FrameUsableAsBaseline(baseline.data(), width, height, kBaselineMinSpread)) {
      ready = false;
      baseline_spread = spread;
      return;
    }
    baseline_spread = spread;
  }

  // 返回 true = 口令框区域变了（字符进去了）；changed 里是变化的像素数。
  bool Changed(int* changed) const {
    std::vector<std::uint32_t> after;
    std::uint32_t after_w = 0;
    std::uint32_t after_h = 0;
    if (!ready || !CaptureSecureDesktopFrame(&after, &after_w, &after_h, nullptr)) {
      return false;
    }
    return BoxRegionChanged(baseline, after,
                            PixelBox{box.left, box.top, box.right, box.bottom}, width, height,
                            changed);
  }
};

CredentialStage EnsurePasswordStage(int session_id, HDESK* desktop);
bool ClearCredentialBox(HDESK* desktop, int session_id, std::string* detail);
bool SendScancodeStrokes(HDESK* desktop, int session_id, const std::vector<KeyStroke>& strokes,
                         std::string* detail, SendResult* total);
bool TypePasswordUnicode(HDESK* desktop, int session_id, std::wstring_view wide,
                         std::string* detail, SendResult* total);
bool TypePassword(const std::string& utf8, HKL layout, bool force_unicode, HDESK* desktop,
                  int session_id, std::string* detail, SendResult* result);

}  // namespace helper_detail
}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_HELPER_INTERNAL_HPP_
