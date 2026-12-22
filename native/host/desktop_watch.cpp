#include "desktop_watch.hpp"

#include "nycdesk/unlock/desktop_restore.hpp"
#include "nycdesk/unlock/platform.hpp"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>

namespace nycdesk::host {
namespace {

// 2 秒：用户解锁之后最多等这么久就恢复。再快没有意义（解锁本身要几百毫秒），
// 再慢用户就开始觉得「黑屏卡住了」。
constexpr DWORD kPollMs = 2000;

// 判据本体在 `unlock::ShouldRestoreDefaultDesktop`（纯逻辑，MinGW 单测逐条钉住）。
// 这里只负责把三条现场事实取出来：输入桌面名、LogonUI 的存活与归属、看门狗有没有上膛。
//
// 为什么不用 `IsSessionLocked`：它把「输入桌面是 Winlogon」当成锁着的一条证据
// （`desktop_secure`），而我们要修的恰恰是「已经解锁、桌面却还在 Winlogon」——
// 用它当判据会永远判「锁着」，看门狗一次都不会动。
bool NeedsRestore(DWORD session_id, std::string* detail) {
  if (!unlock::DesktopRestoreArmed()) {
    return false;
  }
  std::string name;
  std::string desktop_detail;
  const bool desktop_known = unlock::QueryInputDesktopName(&name, &desktop_detail);
  bool running = false;
  bool known = false;
  std::string logonui_detail;
  (void)unlock::IsLogonUIRunning(static_cast<int>(session_id), &running, &known,
                                 &logonui_detail);
  if (!unlock::ShouldRestoreDefaultDesktop(name, desktop_known, known, running,
                                           unlock::DesktopRestoreArmed())) {
    return false;
  }
  if (detail != nullptr) {
    *detail = "input_desktop=" + (desktop_known ? name : std::string("?")) +
              " logonui=0";
  }
  return true;
}

}  // namespace

void StartDesktopWatch() {
  static std::atomic<bool> started{false};
  if (started.exchange(true)) {
    return;
  }
  DWORD session_id = 0;
  if (::ProcessIdToSessionId(::GetCurrentProcessId(), &session_id) == FALSE) {
    // 读不到会话号就不起：拿一个猜的会话号去判 LogonUI 归属，判错会把锁屏界面切走。
    return;
  }
  std::thread([session_id]() {
    std::uint64_t last_beat_ms = 0;
    while (true) {
      ::Sleep(kPollMs);
      // 无条件心跳（每 30 秒一行）：先证明看门狗在跑，再谈它做了什么。
      // 2026-12-22 17:10 现场 `grep -c desktop_restore` = 0，分不清「没触发」与「没在跑」。
      const std::uint64_t now_ms = ::GetTickCount64();
      if (now_ms - last_beat_ms >= 30000) {
        last_beat_ms = now_ms;
        std::printf("desktop_watch alive armed=%d\n", unlock::DesktopRestoreArmed() ? 1 : 0);
        std::fflush(stdout);
      }
      std::string detail;
      if (!NeedsRestore(session_id, &detail)) {
        continue;
      }
      std::string restore_detail;
      std::uint32_t os_error = 0;
      const bool ok = unlock::RestoreDefaultDesktop(&restore_detail, &os_error);
      // 切成功打一行、切失败也打一行：只写 ok=0 事后没法归因（是权限、是锁态、还是别的东西）。
      // 失败**不退出、不重建**，下一拍再试 —— 用户可能还没解锁完。
      std::printf("desktop_restore source=watchdog from=%s ok=%d err=%lu\n", detail.c_str(),
                  ok ? 1 : 0, static_cast<unsigned long>(os_error));
      std::fflush(stdout);
      if (ok) {
        // 成功就**下膛**：一次解锁尝试只需要恢复一次。不下膛的话，只要还在 10 分钟窗口内，
        // 每 2 秒都会切一次 Default —— 用户正在拖窗口时被反复打断。
        unlock::DisarmDesktopRestore();
      }
    }
  }).detach();
}

}  // namespace nycdesk::host
