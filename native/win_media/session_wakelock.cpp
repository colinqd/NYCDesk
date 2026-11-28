#include "session_wakelock.hpp"

#include <windows.h>

namespace nycdesk {
namespace media {
namespace win {
namespace {

// 同线程上的持锁层数。函数内静态而不是命名空间级：避免静态初始化顺序问题，
// 也把「只有这一处能改」写死在类型里。
int& Depth() noexcept {
  static int depth = 0;
  return depth;
}

}  // namespace

SessionWakeLock::SessionWakeLock() noexcept {
  if (Depth() == 0) {
    // 三个 flag 缺一不可：ES_CONTINUOUS 让这个请求一直有效（否则只对下一次休眠生效），
    // ES_DISPLAY_REQUIRED 顶住显示器省电，ES_SYSTEM_REQUIRED 顶住整机休眠。
    // 返回 0 表示失败（理论上只在调用参数非法时），失败就如实记 active_ = false：
    // 拿不到电源请求不该让采集失败，但报告里要能看出「这一轮没压住」。
    active_ = ::SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED) != 0;
  } else {
    active_ = true;  // 已有实例持着，本次只加一层计数
  }
  if (active_) {
    ++Depth();
  }
}

SessionWakeLock::~SessionWakeLock() {
  if (!active_) {
    return;
  }
  --Depth();
  if (Depth() == 0) {
    // 文档要求：清除请求就是**单独**传 ES_CONTINUOUS，不要重传之前的 flags
    //（重传等于把「持续」又置一次，等于没清）。
    ::SetThreadExecutionState(ES_CONTINUOUS);
  }
}

}  // namespace win
}  // namespace media
}  // namespace nycdesk
