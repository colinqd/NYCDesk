// 进程内跑 RunHost 时把**宿主 stdout** 接到临时文件（宿主自己的日志必须可读）。
//
// 为什么进程内跑就必须付这份代价：真宿主进程有独立 stdout，而这里宿主跑在本进程的另一个
// 线程上，它打的 `host_state` / `video_static` / `capture_black` 与用例自己的 CHECK 输出
// 共用 fd 1。断言要读的正是前者，所以只在「宿主跑着」的那一段接过去、期间不做任何 CHECK
// （重定向之后 CHECK 的失败信息也会进文件、从终端上消失），断言全部放在还原之后。
//
// 为什么不用 freopen：stdout 是共用 FILE 对象，重新打开之后连本用例的输出都收不回来；
// `_dup` + `_dup2` 只换 fd 1 指向，还原是逐字节等价的。

#ifndef NYCDESK_TESTS_STDOUT_CAPTURE_HPP_
#define NYCDESK_TESTS_STDOUT_CAPTURE_HPP_

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>

namespace nycdesk {
namespace test {

class StdoutCapture {
 public:
  explicit StdoutCapture(std::string path) : path_(std::move(path)) {
    std::fflush(stdout);
    saved_ = ::_dup(::_fileno(stdout));
    const int fd = ::_open(path_.c_str(), _O_CREAT | _O_WRONLY | _O_TRUNC | _O_BINARY,
                           _S_IREAD | _S_IWRITE);
    if (saved_ < 0 || fd < 0) {
      return;
    }
    (void)::_dup2(fd, ::_fileno(stdout));
    ::_close(fd);
    active_ = true;
  }
  ~StdoutCapture() { Restore(); }
  StdoutCapture(const StdoutCapture&) = delete;
  StdoutCapture& operator=(const StdoutCapture&) = delete;

  void Restore() {
    if (!active_) {
      return;
    }
    std::fflush(stdout);
    (void)::_dup2(saved_, ::_fileno(stdout));
    ::_close(saved_);
    saved_ = -1;
    active_ = false;
  }

  bool active() const { return active_; }

  // 读回已捕获的内容（先还原 fd 1，否则读到的永远是半截）。
  std::string Read() {
    Restore();
    std::ifstream in(path_, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }

 private:
  std::string path_;
  int saved_{-1};
  bool active_{false};
};

// 每个用例一个独立文件名：pid + 进程内递增序号，同进程内先后两条用例不会互相覆盖，
// 也不在用户机器上留固定名文件（CREW：测试不许留持久状态）。
// 不用 GetCurrentProcessId/GetTickCount64 是为了不把 <windows.h> 拉进夹具头 ——
// 它会把 `SendMessage` 宏成 `SendMessageA`，整棵 Channel 跟着改名。
inline std::string TempLogPath(const char* tag) {
  static std::atomic<unsigned> sequence{0};
  return (std::filesystem::temp_directory_path() /
          (std::string("nycdesk-") + tag + "-" +
           std::to_string(static_cast<unsigned long long>(::_getpid())) + "-" +
           std::to_string(sequence.fetch_add(1)) + ".log"))
      .string();
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_STDOUT_CAPTURE_HPP_
