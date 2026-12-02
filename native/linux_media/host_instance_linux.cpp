// 宿主单实例（Linux）：flock + 进程核对。
//
// 与 Windows 版同一套语义（见 host_instance.hpp）：互斥由内核裁定，记录供桌面壳接管。
// 差别只在机制：flock 随 fd 关闭（含进程被杀）自动释放，正好等价于命名互斥体的
// "进程死、锁消失、记录还在"。
//
// 这里不做 pid 文件式的"存在即占用"判断：那会把崩溃残留当成活锁，于是要么永远起不来，
// 要么把别人的进程当成自己。记录的格式与读写都在 common。

#include "nycdesk/platform/host_instance.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace nycdesk {
namespace platform {
namespace {

int g_lock_fd = -1;
std::string g_metadata_directory;
std::string g_metadata_file;
int g_pid = 0;

std::string JoinPath(const std::string& directory, const std::string& name) {
  if (directory.empty()) {
    return name;
  }
  std::string path = directory;
  if (path.back() != '/') {
    path.push_back('/');
  }
  path += name;
  return path;
}

bool ReadTextFile(const std::string& path, std::string* text) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return false;
  }
  std::string buffer;
  char chunk[4096];
  // 64 KiB 上限：这是十来个字段，读到异常大的文件只可能是坏文件或别人的东西。
  while (buffer.size() < 64 * 1024) {
    const ssize_t read = ::read(fd, chunk, sizeof(chunk));
    if (read < 0) {
      if (errno == EINTR) {
        continue;
      }
      ::close(fd);
      return false;
    }
    if (read == 0) {
      break;
    }
    buffer.append(chunk, static_cast<std::size_t>(read));
  }
  ::close(fd);
  *text = std::move(buffer);
  return true;
}

std::string FileNameOf(const std::string& path) {
  const std::size_t at = path.find_last_of('/');
  return at == std::string::npos ? path : path.substr(at + 1);
}

bool ProcessAlive(int pid) {
  if (pid <= 0) {
    return false;
  }
  if (::kill(static_cast<pid_t>(pid), 0) == 0) {
    return true;
  }
  // EPERM = 进程存在但信号被拒。它仍然占着那把锁，不能当成"已经死了"去接管。
  return errno == EPERM;
}

// /proc/<pid>/stat 的 starttime（自开机起的时钟 tick）。Linux 上它是 pid 复用的判据：
// 单看 /proc 存在与否，一个被复用的 PID 会让"持有者还活着"成立。
std::uint64_t ProcStartTime(int pid) {
  const std::string path = "/proc/" + std::to_string(pid) + "/stat";
  std::string text;
  if (!ReadTextFile(path, &text)) {
    return 0;
  }
  // comm 里可能有空格与括号，所以从最后一个 ')' 之后开始切字段。
  const std::size_t close = text.find_last_of(')');
  if (close == std::string::npos) {
    return 0;
  }
  std::vector<std::string> fields;
  std::size_t begin = close + 1;
  while (begin < text.size() && fields.size() < 20) {
    while (begin < text.size() && text[begin] == ' ') {
      ++begin;
    }
    std::size_t end = text.find(' ', begin);
    if (end == std::string::npos) {
      end = text.size();
    }
    fields.push_back(text.substr(begin, end - begin));
    begin = end;
  }
  // 字段 3 是 state；starttime 是整行的第 22 个字段 → 相对这里第 19 个（0 起）。
  if (fields.size() < 20) {
    return 0;
  }
  return std::strtoull(fields[19].c_str(), nullptr, 10);
}

std::string ProcComm(int pid) {
  const std::string path = "/proc/" + std::to_string(pid) + "/comm";
  std::string text;
  if (!ReadTextFile(path, &text)) {
    return std::string();
  }
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
    text.pop_back();
  }
  return text;
}

void ExeFacts(const std::string& exe_path, std::uint64_t* size, std::uint64_t* mtime_ms) {
  *size = 0;
  *mtime_ms = 0;
  if (exe_path.empty()) {
    return;
  }
  struct stat info {};
  if (::stat(exe_path.c_str(), &info) != 0) {
    return;
  }
  *size = static_cast<std::uint64_t>(info.st_size);
  *mtime_ms = static_cast<std::uint64_t>(info.st_mtim.tv_sec) * 1000ULL +
              static_cast<std::uint64_t>(info.st_mtim.tv_nsec) / 1000000ULL;
}

}  // namespace

std::uint64_t ProcessStartTime(int pid) { return pid > 0 ? ProcStartTime(pid) : 0; }

bool HostInstanceProcessMatches(const HostInstanceOwner& owner) {
  if (!ProcessAlive(owner.pid)) {
    return false;
  }
  const std::string expected =
      owner.exe_path.empty() ? std::string("nycdesk_host") : FileNameOf(owner.exe_path);
  if (ProcComm(owner.pid) != expected) {
    return false;
  }
  if (owner.start_time != 0 && ProcStartTime(owner.pid) != owner.start_time) {
    return false;
  }
  return true;
}

std::string SelfExecutablePath() {
  std::vector<char> buffer(4096);
  const ssize_t length = ::readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
  if (length <= 0 || static_cast<std::size_t>(length) >= buffer.size()) {
    return std::string();
  }
  return std::string(buffer.data(), static_cast<std::size_t>(length));
}

HostInstanceResult AcquireHostInstance(const HostInstanceRequest& request) {
  HostInstanceResult result;
  result.self_pid = static_cast<int>(::getpid());
  if (g_lock_fd >= 0) {
    result.kind = HostInstanceResult::Kind::kUnavailable;
    result.reason = "already_acquired";
    return result;
  }
  if (request.metadata_directory.empty() || request.scope.empty()) {
    result.kind = HostInstanceResult::Kind::kUnavailable;
    result.reason = request.metadata_directory.empty() ? "no_app_data_directory" : "empty_scope";
    return result;
  }
  std::error_code ignored;
  std::filesystem::create_directories(request.metadata_directory, ignored);

  if (HostInstanceTestProfileBlocked(request, &HostInstanceProcessMatches, &result)) {
    return result;
  }

  const std::string scope_key = HostInstanceScopeKey(request.scope);
  const std::string lock_name = HostInstanceLockName(scope_key, request.profile);
  const std::string lock_path = JoinPath(request.metadata_directory, lock_name + ".mutex");
  const int fd = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0) {
    result.kind = HostInstanceResult::Kind::kUnavailable;
    result.reason = "open_lock_failed";
    return result;
  }
  if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
    ::close(fd);
    return HostInstanceRefusedByHolder(request, &HostInstanceProcessMatches,
                                       "held_without_metadata");
  }

  g_lock_fd = fd;
  g_metadata_directory = request.metadata_directory;
  g_metadata_file = HostInstanceMetadataFileName(scope_key, request.profile);
  g_pid = static_cast<int>(::getpid());

  HostInstanceRequest effective = request;
  if (effective.exe_path.empty()) {
    effective.exe_path = SelfExecutablePath();
  }
  std::uint64_t exe_size = 0;
  std::uint64_t exe_mtime_ms = 0;
  ExeFacts(effective.exe_path, &exe_size, &exe_mtime_ms);
  return CompleteHostInstanceAcquisition(effective, scope_key, g_pid, ProcStartTime(g_pid),
                                         exe_size, exe_mtime_ms, &HostInstanceProcessMatches);
}

void ReleaseHostInstance() {
  if (!g_metadata_file.empty()) {
    RemoveHostInstanceOwnerFile(g_metadata_directory, g_metadata_file, g_pid);
    g_metadata_file.clear();
    g_metadata_directory.clear();
  }
  g_pid = 0;
  if (g_lock_fd >= 0) {
    ::flock(g_lock_fd, LOCK_UN);
    ::close(g_lock_fd);
    g_lock_fd = -1;
  }
}

}  // namespace platform
}  // namespace nycdesk
