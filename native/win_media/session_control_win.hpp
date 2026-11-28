// Windows 会话控制后端的唯一导出点（锁屏 + 隐私遮罩）。
//
// 为什么这个头在平台目录而不是 native/common/include：里面没有任何平台类型（只返回
// common 的接口指针），但它**只有** Windows 平台实现，和 device_identity.hpp 同一条
// 归属——common 不该被一个只有一份实现的东西牵着走。host 壳按平台决定要不要 include。

#ifndef NYCDESK_WIN_MEDIA_SESSION_CONTROL_WIN_HPP_
#define NYCDESK_WIN_MEDIA_SESSION_CONTROL_WIN_HPP_

#include "nycdesk/session/session_control.hpp"

namespace nycdesk {
namespace platform {

// 进程内唯一的会话控制后端（同一时刻只该有一个遮罩窗口，两个实例会互相盖住对方）。
//
// 生命周期是**进程级**且刻意不回收：对象内部有一条消息循环线程与一个窗口，
// 在进程退出时由 OS 一并收掉。用 new 而不是函数内静态对象，是因为静态析构发生在
// CRT 收尾阶段，那时再去 PostMessage 唤醒一个已经不可靠的线程只会把退出路径弄崩。
session::SessionControlBackend* WindowSessionControl();

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_SESSION_CONTROL_WIN_HPP_
