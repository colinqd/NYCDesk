// 见 x11_io_guard.hpp 的理由。这里只做两件事：装处理器、按线程记住跳回点。

#include "x11_io_guard.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace nycdesk {
namespace linux_media {
namespace {

std::atomic<std::uint64_t> g_epoch{0};
// 当前线程的跳回点。指向栈上的 sigjmp_buf（XioGuard 的成员），只有在 Guard 存活期间有效。
thread_local sigjmp_buf* t_jump = nullptr;

int OnXioError(Display* /*display*/) {
  g_epoch.fetch_add(1, std::memory_order_relaxed);
  if (t_jump != nullptr) {
    siglongjmp(*t_jump, 1);
  }
  // 没埋跳回点：保持 Xlib 的默认语义（打印 + exit），不假装这条路径已经被处理。
  std::fprintf(stderr, "x11_io_guard: IO 错误发生在没有 XioGuard 的线程/路径上，按 Xlib 默认退出\n");
  std::exit(1);
}

}  // namespace

std::uint64_t XioEpoch() noexcept { return g_epoch.load(std::memory_order_relaxed); }

void InstallXioHandler() noexcept {
  static std::once_flag once;
  std::call_once(once, []() { XSetIOErrorHandler(&OnXioError); });
}

XioGuard::XioGuard() noexcept : prev_(t_jump) { t_jump = &buf_; }

XioGuard::~XioGuard() { t_jump = prev_; }

}  // namespace linux_media
}  // namespace nycdesk
