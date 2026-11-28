// 会话电源请求的契约单测（MSVC ctest 用例，suite: session_wakelock）。
//
// 为什么这条必须有测试：「析构里忘记还原」不会有任何错误码，也不会有用户报障 ——
// 它的表现是**这台机器从此不再自动省电/休眠**，只在长期功耗与烤机数据里才看得出来；
// 反过来「还原过头」会把别处的请求一起清掉，同样静默。
//
// 观测手段：`SetThreadExecutionState(ES_CONTINUOUS)` 的**返回值是调用前的状态**（文档行为），
// 所以它正好是这条请求的探针 —— 但它同时会清掉请求，因此「置起」与「还原」必须用两个
// 独立的场景来验，不能在同一个作用域里查两次。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <cstdio>

#include "session_wakelock.hpp"

#include "win_test_support.hpp"

namespace {

using nycdesk::media::win::SessionWakeLock;


// 读一次当前线程的电源请求。副作用：调用之后请求被清空（ES_CONTINUOUS 单独调用即清除）。
EXECUTION_STATE Probe() { return ::SetThreadExecutionState(ES_CONTINUOUS); }

constexpr EXECUTION_STATE kWakeBits = ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED;

}  // namespace

int main() {
  // 1) 持锁期间：探针读到的「调用前状态」必须带着 display/system 两位。
  //    探针本身把请求清掉了，所以这里只验「置起」这一半。
  {
    Probe();
    SessionWakeLock lock;
    EXPECT(lock.active());
    const EXECUTION_STATE observed = Probe();
    EXPECT((observed & ES_DISPLAY_REQUIRED) != 0);
    EXPECT((observed & ES_SYSTEM_REQUIRED) != 0);
  }

  // 2) **中途不探针**，析构之后再读 —— 读到的必须「没有请求」。
  //    这是「析构即恢复」的正面证据：析构里若没发 ES_CONTINUOUS，这一读就会读到两位还在。
  {
    Probe();
    {
      SessionWakeLock lock;
      EXPECT(lock.active());
    }
    const EXECUTION_STATE observed = Probe();
    EXPECT((observed & kWakeBits) == 0);
  }

  // 3) 嵌套两个实例：析构掉内层不许把请求清掉（换级/重建时两个对象会短暂共存），
  //    只有最后一个析构才还原。
  {
    Probe();
    {
      SessionWakeLock outer;
      EXPECT(outer.active());
      {
        SessionWakeLock inner;
        EXPECT(inner.active());
      }
      const EXECUTION_STATE after_inner = Probe();
      EXPECT((after_inner & ES_DISPLAY_REQUIRED) != 0);
      EXPECT((after_inner & ES_SYSTEM_REQUIRED) != 0);
      // 探针把请求清了；重新置起，让 outer 的析构有一个「要清的东西」可以清。
      ::SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
    }
    const EXECUTION_STATE after_outer = Probe();
    EXPECT((after_outer & kWakeBits) == 0);
  }

  return win_test::Finish("session_wakelock");
}
