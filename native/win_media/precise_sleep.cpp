#include "precise_sleep.hpp"

#include <windows.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace nycdesk {
namespace media {
namespace win {
namespace {

struct ThreadTimer {
  HANDLE handle{nullptr};

  ThreadTimer() {
    handle = ::CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_ALL_ACCESS);
  }
  ~ThreadTimer() {
    if (handle != nullptr) {
      ::CloseHandle(handle);
    }
  }
  ThreadTimer(const ThreadTimer&) = delete;
  ThreadTimer& operator=(const ThreadTimer&) = delete;
};

}  // namespace

void PreciseSleepMs(std::uint32_t ms) {
  if (ms == 0) {
    ::Sleep(0);
    return;
  }
  thread_local ThreadTimer timer;
  if (timer.handle == nullptr) {
    ::Sleep(ms);
    return;
  }
  LARGE_INTEGER due;
  due.QuadPart = -static_cast<LONGLONG>(ms) * 10000LL;
  if (::SetWaitableTimer(timer.handle, &due, 0, nullptr, nullptr, FALSE) == FALSE) {
    ::Sleep(ms);
    return;
  }
  (void)::WaitForSingleObject(timer.handle, INFINITE);
}

}  // namespace win
}  // namespace media
}  // namespace nycdesk
