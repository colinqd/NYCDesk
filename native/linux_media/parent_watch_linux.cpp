// 父进程看门狗（Linux）：轮询 /proc 判断父进程还在不在。
//
// 为什么不是 `prctl(PR_SET_PDEATHSIG)`：那条路的默认动作是杀掉进程，宿主来不及放 flock、
// 删实例记录、停采集 —— 兜底的"收尸"就变成了下一个宿主去捡无主锁。这里要的是**收工**，
// 所以判定结果交给上层（置 stop_requested），由宿主走正常退出路径。
//
// 为什么核对创建时刻：/proc/<pid>/stat 的第 22 个字段是进程创建时刻。父进程退出后 PID 可能
// 被别的进程复用，只看"这个 pid 还在"会把一个陌生进程当成父进程，于是宿主永远收不了工。
// start time 变了就是"不是它了"。

#include "nycdesk/platform/parent_watch.hpp"

#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <string>
#include <thread>

#include "nycdesk/platform/host_instance.hpp"

namespace nycdesk {
namespace platform {
namespace {

// 一拍的长度：宿主空闲时的退出延迟上限。Windows 那条等的是句柄，延迟同量级。
constexpr std::chrono::milliseconds kPollInterval(200);

// 僵尸也算"结束了"：进程退出后如果没人 wait 它，/proc 项会留着，start time 也没变。
// 只看 start time 会把一个已经结束的进程当成还活着，宿主于是永远收不了工
// （实测过：拿自己 fork 出来的子进程当被观察对象，就卡在这里）。观察对象通常是父进程，
// 但这条判据不该依赖"谁会去 reap 它"。
bool ParentIsZombie(int pid) {
  std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
  std::string line;
  if (!std::getline(stat, line)) {
    return false;  // 读不到就交给下面两条判据，不在这里断言
  }
  const std::size_t close = line.rfind(')');
  return close != std::string::npos && close + 2 < line.size() && line[close + 2] == 'Z';
}

bool ParentIsGone(int pid, std::uint64_t start_time) {
  if (start_time != 0) {
    // 创建时刻变了 = 这个 pid 现在是另一个进程（父进程早就没了）。
    return ProcessStartTime(pid) != start_time || ParentIsZombie(pid);
  }
  // 拿不到创建时刻（/proc 读不了）时退回"这个 pid 还在不在"。这一支会被 PID 复用骗到，
  // 但那只会让宿主**多活一会儿**，不会误杀：宁可晚收工，也不要凭一个读不到的事实收工。
  return (::kill(pid, 0) != 0 && errno == ESRCH) || ParentIsZombie(pid);
}

}  // namespace

bool WaitForParentExit(int parent_pid, const std::atomic<bool>& stop) {
  const std::uint64_t start_time = ProcessStartTime(parent_pid);
  if (ParentIsGone(parent_pid, start_time)) {
    return true;
  }
  while (!stop.load()) {
    std::this_thread::sleep_for(kPollInterval);
    if (stop.load()) {
      return false;
    }
    if (ParentIsGone(parent_pid, start_time)) {
      return true;
    }
  }
  return false;
}

}  // namespace platform
}  // namespace nycdesk
