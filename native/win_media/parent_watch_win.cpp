// 父进程看门狗（Windows）：等父进程的**句柄**。
//
// 为什么用句柄而不是轮询 PID：PID 会被复用，轮询会在父进程死后把别的进程当成它继续等下去，
// 于是孤儿永远收不了工。进程句柄是被内核钉住的那个对象，句柄信号了就是**那个**进程结束了。
//
// 这里只有 OS 调用：等多久、等到了之后做什么（置 stop_requested、走正常退出）在
// native/host/main.cpp 与 parent_watch.hpp 里。

#include "nycdesk/platform/parent_watch.hpp"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace nycdesk {
namespace platform {
namespace {

// 等一拍的长度：它同时是"Stop() 之后多久能 join 上"和"父进程退出后多久被发现"的上限。
// 100ms 对用户不可感知，对进程来说是纯睡眠（不占 CPU）。
constexpr DWORD kPollMs = 100;

}  // namespace

bool WaitForParentExit(int parent_pid, const std::atomic<bool>& stop) {
  HANDLE process = ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(parent_pid));
  if (process == nullptr) {
    // ERROR_INVALID_PARAMETER = 没有这个 PID：父进程在开始观察之前就已经没了（从它起完我们
    // 到我们开始观察之间的窗口）。宿主没有主人，按"结束了"处理。
    // 其余错误（权限、句柄耗尽）是环境问题：不认领，交给调用方降级并留证据。
    return ::GetLastError() == ERROR_INVALID_PARAMETER;
  }
  bool gone = false;
  while (!stop.load()) {
    const DWORD waited = ::WaitForSingleObject(process, kPollMs);
    if (waited == WAIT_OBJECT_0) {
      gone = true;
      break;
    }
    if (waited != WAIT_TIMEOUT) {
      // 句柄不可等了（理论上不会在 OpenProcess 成功后发生）：不再认领这次观察。
      break;
    }
  }
  ::CloseHandle(process);
  return gone;
}

}  // namespace platform
}  // namespace nycdesk
