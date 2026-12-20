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
  // WAIT_ABANDONED 也是**拿到了**：前一个持有者（例如注入到一半被停掉的服务或助手进程）
  // 没 ReleaseMutex 就退出了，WaitForSingleObject 在返回 WAIT_ABANDONED 的同时把所有权
  // 授予本线程。把它当「抢不到」直接 return，会留下一个「操作系统认为我们持有、我们自己
  // 不知道」的锁 —— 之后每一路注入（含解锁）都会永久拿不到槽位，直到本进程退出。
  // 触发面是「注入口令中途停服务」，而那条路径恰好最需要下一次解锁能正常工作。
  const DWORD waited = ::WaitForSingleObject(handle_, 0);
  if (waited != WAIT_OBJECT_0 && waited != WAIT_ABANDONED) {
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
