// 宿主侧的锁屏画面通道：把「起 SYSTEM 助手 + 打开共享段」收成一个 SessionControlBackend
// 可以直接返回的对象。
//
// 放在 unlock 库而不是 win_media：这条通道的协议（令牌、对象名、共享段布局）与
// 本机助手服务是同一份知识，拆到两个目录就会有两份对象名拼法。win_media 只需要
// 返回这个指针，平台 LOC 预算也不会被它撑破。

#ifndef NYCDESK_UNLOCK_LOCK_SCREEN_HPP_
#define NYCDESK_UNLOCK_LOCK_SCREEN_HPP_

#include "nycdesk/session/session_control.hpp"

namespace nycdesk {
namespace unlock {

// 进程级单例（一次只允许一条锁屏共享：锁屏只有一个安全桌面）。
// 返回的对象由库持有，调用方只借指针；Start/Stop 必须成对。
session::LockScreenChannel* LockScreenChannelInstance();

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_LOCK_SCREEN_HPP_
