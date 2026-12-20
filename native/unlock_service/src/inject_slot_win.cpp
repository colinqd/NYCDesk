// 单机注入互斥的实现。理由见头文件（服务与锁屏画面助手共用一把）。

#include "nycdesk/unlock/inject_slot_win.hpp"

namespace nycdesk {
namespace unlock {

bool InjectorSlot::TryAcquire() {
  if (held_) {
    return true;
  }
  if (handle_ == nullptr) {
    handle_ = ::CreateMutexW(nullptr, FALSE, L"Global\\NYCDeskInjectorSlot");
    // 打不开（权限不足）时按「拿不到通道」处理：宁可不打字，也不能两个进程一起打。
    if (handle_ == nullptr) {
      return false;
    }
  }
  if (::WaitForSingleObject(handle_, 0) != WAIT_OBJECT_0) {
    return false;
  }
  held_ = true;
  return true;
}

void InjectorSlot::Release() {
  if (held_ && handle_ != nullptr) {
    ::ReleaseMutex(handle_);
  }
  held_ = false;
}

}  // namespace unlock
}  // namespace nycdesk
