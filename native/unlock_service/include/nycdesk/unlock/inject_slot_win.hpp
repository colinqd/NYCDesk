// 单机注入互斥（跨进程）：服务与锁屏画面助手共用同一把。
//
// 为什么必须共享同一个对象：解锁助手在登录界面上逐字符输入口令时，锁屏画面助手若同时
// SendInput，两串字符会交错进**同一个**登录框 —— 用户看到的是「密码被拆开」，而两边的
// 日志各自都正常（SendInput 都返回成功）。NYCD-316/320 的人审把这条列为已知缺口：
// 当时只有宿主进程内的一把闸门（手动⇄自动），锁屏画面输入走的是另一条进程。
//
// 语义固定为「抢不到就拒绝，不排队」：注入是毫秒级动作，排队只会让按键比手指晚到；
// 丢掉一次用户会重按，交错一次他只会以为密码输错了。
//
// 名字必须带 Global\ 前缀：服务在会话 0、助手在交互会话，Local\ 前缀两边看不到同一个对象。

#ifndef NYCDESK_UNLOCK_INJECT_SLOT_WIN_HPP_
#define NYCDESK_UNLOCK_INJECT_SLOT_WIN_HPP_

#include <windows.h>

namespace nycdesk {
namespace unlock {

class InjectorSlot {
 public:
  InjectorSlot() = default;
  InjectorSlot(const InjectorSlot&) = delete;
  InjectorSlot& operator=(const InjectorSlot&) = delete;
  ~InjectorSlot() { Release(); }

  // 非阻塞：拿不到就返回 false（调用方必须放弃这一次注入，不得排队）。
  bool TryAcquire();
  void Release();
  // 本次是否真的持有（调用方据此决定注入还是跳过）。
  bool held() const noexcept { return held_; }

 private:
  HANDLE handle_{nullptr};
  bool held_{false};
};

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_INJECT_SLOT_WIN_HPP_
