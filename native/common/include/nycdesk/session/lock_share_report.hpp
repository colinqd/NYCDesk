// 锁屏画面共享失败分类 → 线上原因码（session.lock_share_state，schema_rev 32）。
//
// 为什么要有这一层而不是让宿主直接填 protocol 枚举：失败分类是会话层词汇
// （LockShareFailure），平台/解锁库只报它；而它到 wire 值的映射是一份**独立事实**，
// 写错的表现是主控端拿着「服务忙」的文案去让用户重装服务。抽成纯函数之后，四种分类
// 的映射能在没有锁屏的机器上用单测钉住。
//
// 为什么放在 common 而不是 session_control.hpp：那个头被平台层包含，平台层不许看见
// 协议结构体（boundary 规则）。这里只在会话层（宿主）使用。

#ifndef NYCDESK_SESSION_LOCK_SHARE_REPORT_HPP_
#define NYCDESK_SESSION_LOCK_SHARE_REPORT_HPP_

#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/session_control.hpp"

namespace nycdesk {
namespace session {

// 显式列全、**不写 default**：新增一个分类时让 -Wswitch 在编译期报错（构建是 WERROR），
// 逼着映射的人当场表态。运行期兜底 Local 只作保险，不能替代那道编译期信号。
inline protocol::LockShareReason LockShareReasonFor(LockShareFailure failure) noexcept {
  switch (failure) {
    case LockShareFailure::None:
      return protocol::LockShareReason::Ok;
    case LockShareFailure::ServiceUnavailable:
      return protocol::LockShareReason::ServiceUnavailable;
    case LockShareFailure::ServiceBusy:
      return protocol::LockShareReason::ServiceBusy;
    case LockShareFailure::ServiceTooOld:
      return protocol::LockShareReason::ServiceTooOld;
    case LockShareFailure::Local:
      return protocol::LockShareReason::Local;
  }
  return protocol::LockShareReason::Local;
}

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_LOCK_SHARE_REPORT_HPP_
