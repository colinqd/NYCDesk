#include "nycdesk/unlock/lock_stop_event_win.hpp"

#include <windows.h>

namespace nycdesk {
namespace unlock {

bool ResetLockShareStopEvent(void* stop_event) noexcept {
  if (stop_event == nullptr) {
    return false;
  }
  const HANDLE handle = static_cast<HANDLE>(stop_event);
  // 先问「现在是不是置位的」再清：这个布尔值就是「上一轮 Stop 的信号漏到这一轮」的证据。
  const bool was_signaled = ::WaitForSingleObject(handle, 0) == WAIT_OBJECT_0;
  ::ResetEvent(handle);
  return was_signaled;
}

}  // namespace unlock
}  // namespace nycdesk
