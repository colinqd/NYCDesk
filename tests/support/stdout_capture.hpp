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
#include <sys/stat.h>

// 同一条「换 fd 1 指向」的语义在两套 libc 上各有一套名字：POSIX 是 dup/dup2/open/close，
// MSVC 与 MinGW 是带下划线的 CRT 版本（且需要 _O_BINARY，否则写出来的日志会被换行转换）。
// 这里只做名字适配，语义不走两条路 —— 否则同一个夹具在两个平台上验的不是同一件事。
#if defined(_WIN32)
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif

namespace nycdesk {
namespace test {
namespace detail {

#if defined(_WIN32)
inline int DuplicateFd(int fd) { return ::_dup(fd); }
inline int DuplicateTo(int fd, int target) { return ::_dup2(fd, target); }
inline int OpenTruncated(const char* path) {
  return ::_open(path, _O_CREAT | _O_WRONLY | _O_TRUNC | _O_BINARY, _S_IREAD | _S_IWRITE);
}
inline int CloseFd(int fd) { return ::_close(fd); }
inline int StdoutFd() { return ::_fileno(stdout); }
inline int StderrFd() { return ::_fileno(stderr); }
inline long ProcessId() { return static_cast<long>(::_getpid()); }
#else
inline int DuplicateFd(int fd) { return ::dup(fd); }
inline int DuplicateTo(int fd, int target) { return ::dup2(fd, target); }
inline int OpenTruncated(const char* path) {
  return ::open(path, O_CREAT | O_WRONLY | O_TRUNC, S_IRUSR | S_IWUSR);
}
inline int CloseFd(int fd) { return ::close(fd); }
inline int StdoutFd() { return ::fileno(stdout); }
inline int StderrFd() { return ::fileno(stderr); }
inline long ProcessId() { return static_cast<long>(::getpid()); }
#endif

}  // namespace detail

class StdoutCapture {
 public:
  explicit StdoutCapture(std::string path, bool capture_stderr = false)
      : path_(std::move(path)) {
    std::fflush(stdout);
    saved_ = detail::DuplicateFd(detail::StdoutFd());
    if (capture_stderr) {
      std::fflush(stderr);
      saved_err_ = detail::DuplicateFd(detail::StderrFd());
    }
    const int fd = detail::OpenTruncated(path_.c_str());
    if (saved_ < 0 || fd < 0 || (capture_stderr && saved_err_ < 0)) {
      return;
    }
    (void)detail::DuplicateTo(fd, detail::StdoutFd());
    if (capture_stderr) {
      (void)detail::DuplicateTo(fd, detail::StderrFd());
    }
    detail::CloseFd(fd);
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
    std::fflush(stderr);
    (void)detail::DuplicateTo(saved_, detail::StdoutFd());
    detail::CloseFd(saved_);
    saved_ = -1;
    if (saved_err_ >= 0) {
      (void)detail::DuplicateTo(saved_err_, detail::StderrFd());
      detail::CloseFd(saved_err_);
      saved_err_ = -1;
    }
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
  int saved_err_{-1};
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
           std::to_string(static_cast<unsigned long long>(detail::ProcessId())) + "-" +
           std::to_string(sequence.fetch_add(1)) + ".log"))
      .string();
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_STDOUT_CAPTURE_HPP_
