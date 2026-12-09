// X 连接「死掉」的处理：Xlib 的默认 IO 错误处理器是 exit(1)。
//
// 为什么非处理不可（2026-12-09，NYCD-194 实测）：X server 重启一次——真实桌面上重启显示管理器、
// WSL 重启、合成器崩溃、运维换分辨率顺手重启 Xvfb——宿主进程会**当场消失**，日志里只留一行
// `XIO: fatal IO error 0 (Success) on X server ":99"`。进程被杀而不是走收工路径，意味着实例锁、
// 会话身份、正按着的键、systemd 之外的任何拉活手段都一起断在半路：用户看到的是「控制端断开」，
// 而运维看不出是因为显示服务没了。实测证据见 reports/NYCD-194.md。
//
// 做法有两条边界，缺一条都不成：
//   1. **不让 Xlib exit**：装一个自己的 IO 错误处理器，把「这条连接已经死了」表达成一次
//      siglongjmp，回到调用方事先用 sigsetjmp 埋好的点。Xlib 的这个处理器必须**不返回**，
//      所以只能跳，不能 `return 0`（返回等于 exit）。
//   2. **不重复用死连接**：每次跳回来都把代数（Epoch）加一，后端据此丢弃旧连接——
//      下一次 Init/EnsureOpen 重开一条新的，而不是在死连接上继续发请求（那会立刻再跳一次）。
//
// 只装在会碰 X 的线程上：sigjmp_buf 是线程局部的，跨线程跳是未定义行为。捕获在自己的线程、
// 注入在会话线程，各自装各自的，互不影响。没装 Guard 的线程里发生 IO 错误时**仍然走 Xlib 的
// 默认行为**（打印后 exit）：那说明还有一条我们没覆盖到的路径，静默继续只会更坏。

#ifndef NYCDESK_LINUX_MEDIA_X11_IO_GUARD_HPP_
#define NYCDESK_LINUX_MEDIA_X11_IO_GUARD_HPP_

#include <csetjmp>
#include <cstdint>

#include "x11_internal.hpp"

namespace nycdesk {
namespace linux_media {

// 进程内「X 连接死过几次」。后端开连接时记下当时的值，与当前值不等就说明这条连接已经死了。
std::uint64_t XioEpoch() noexcept;

// 装上自己的 IO 错误处理器（幂等）。没装过时 Xlib 会把任何一次 IO 错误变成进程退出。
void InstallXioHandler() noexcept;

// 在当前线程的 X 调用外面埋一个跳回点。用法固定为：
//     XioGuard guard;
//     if (sigsetjmp(*guard.buffer(), 1) != 0) { /* 连接死了 */ }
//     ...碰 X 的调用...
class XioGuard {
 public:
  XioGuard() noexcept;
  ~XioGuard();
  XioGuard(const XioGuard&) = delete;
  XioGuard& operator=(const XioGuard&) = delete;

  sigjmp_buf* buffer() noexcept { return &buf_; }

 private:
  sigjmp_buf buf_{};
  sigjmp_buf* prev_{nullptr};
};

}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_X11_IO_GUARD_HPP_
