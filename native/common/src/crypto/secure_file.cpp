// 安全落盘实现（见头文件）。
//
// 本文件与 crypto/random.cpp 是 native/common 里仅有的两个含平台头的 TU：
// 原子替换与文件 ACL 没有平台中立的实现，只能按平台分派。

#include "nycdesk/crypto/secure_file.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
#include <thread>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/random.hpp"

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX  // MinGW 的 c++config.h 已预定义；MSVC 需要显式关掉 min/max 宏
#define NOMINMAX
#endif
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

#include <limits>

#else

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>

#endif

namespace nycdesk {
namespace crypto {
namespace {

namespace fs = std::filesystem;

// 「文件正在被替换」是一个瞬时窗口（微秒级），等一两毫秒就能跨过去；重试 3 次仍失败
// 才按错误上报，总代价上限约 3 ms。
// 为什么不能直接上抛：并发首连时读者与写者的替换撞上，会把一次正常读取变成 IoError
// （NYCD-82 的偶发失败就是这一条）。
//
// 窗口有两种形态，**都必须重试**（2026-12-02 实测，本机 NTFS）：
//   * 拿得到名字但打不开：ERROR_SHARING_VIOLATION / ERROR_ACCESS_DENIED；
//   * **名字本身短暂解析不到**：ERROR_FILE_NOT_FOUND。这一条反直觉——即使写者用的是
//     FileRenameInfoEx + POSIX 语义（文档称原子替换），2 万次替换里读者仍撞到 8602 次
//     FILE_NOT_FOUND（替换全部成功、写者零错误）。所以「不存在」在这里不能当作终局判断，
//     否则读者会把「正在被替换」读成「没有记录」，对 pin 而言那等于重新 TOFU。
constexpr int kTransientAttempts = 3;
constexpr std::chrono::milliseconds kTransientBackoff{1};

// 单次读取的结果。三种失败必须分开：kNotFound/kTransient 是「再来一次就好」（重试窗口内的
// 缺席与共享冲突），kFailed 是「这个文件真的不行」——混成一个 IoError 就是原来的毛病。
enum class ReadOutcome : std::uint8_t { kOk, kNotFound, kTransient, kFailed };

#if defined(_WIN32)

// 这几个都是「等一会儿就好」的共享冲突：替换期间目标名短暂不可打开。
// 实测（2026-12-01，本机 NTFS）：读者拿到 ERROR_SHARING_VIOLATION(32)，
// 写者拿到 ERROR_ACCESS_DENIED(5)。
bool IsTransientSharingError(DWORD error) {
  return error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION ||
         error == ERROR_LOCK_VIOLATION || error == ERROR_DELETE_PENDING;
}

// UTF-8 → UTF-16。失败返回 false（非法 UTF-8 或过长）。
bool Utf8ToWide(const std::string& text, std::wstring* out) {
  if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return false;
  }
  const int length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                           static_cast<int>(text.size()), nullptr, 0);
  if (length <= 0) {
    return false;
  }
  out->assign(static_cast<std::size_t>(length), L'\0');
  return ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                               static_cast<int>(text.size()), out->data(), length) == length;
}

#endif  // _WIN32

#if defined(_WIN32)
// 把文件权限收窄到「当前用户可读写」：
//   D:P（DACL 受保护，不继承父目录的 ACE）
//   (A;;FA;;;OW) 所有者 FULL
//   (A;;FA;;;SY) LocalSystem FULL（服务/备份需要）
//   (A;;FR;;;BA) Administrators 只读（排障可读，不能改）
//
// 在**创建临时文件时**就通过 SECURITY_ATTRIBUTES 带上（NYCD-350 F-04）：先按父目录
// 继承 ACL 建出来、写完再 SetNamedSecurityInfoW 的旧做法，在 ProgramData 这类
// 「Users 可读」的父目录下会留一个同机其他用户可读的窗口（崩溃残留则长期可读）。
// POSIX 的临时文件创建时就是 0600，同一口径。
Status BuildRestrictedDescriptor(PSECURITY_DESCRIPTOR* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"D:P(A;;FA;;;OW)(A;;FA;;;SY)(A;;FR;;;BA)", SDDL_REVISION_1, out, nullptr)) {
    return Status::IoError;
  }
  return Status::Ok;
}
#endif

void RemoveQuietly(const std::string& path) {
  std::error_code error;
  fs::remove(path, error);
}

std::string MakeTempPath(const std::string& path) {
  std::uint8_t nonce[8] = {};
  if (!IsOk(RandomBytes(nonce, sizeof(nonce)))) {
    return std::string();  // 调用方按 IoError 处理：没有随机后缀就不写临时文件
  }
  char suffix[32] = {};
  std::snprintf(suffix, sizeof(suffix), ".tmp-%02x%02x%02x%02x%02x%02x%02x%02x", nonce[0], nonce[1],
                nonce[2], nonce[3], nonce[4], nonce[5], nonce[6], nonce[7]);
  return path + suffix;
}

// 单次读取（不重试）。读者打开的句柄必须带 FILE_SHARE_DELETE，否则「读者在读书」
// 本身就会让写者的替换失败——把一个读操作变成别人的写失败，是这条路径最容易漏的一半。
ReadOutcome ReadWholeFileOnce(const std::string& path, std::string* out) {
#if defined(_WIN32)
  std::wstring wide;
  if (!Utf8ToWide(path, &wide)) {
    return ReadOutcome::kFailed;
  }
  const HANDLE handle =
      ::CreateFileW(wide.c_str(), GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    const DWORD error = ::GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ||
        error == ERROR_INVALID_NAME) {
      return ReadOutcome::kNotFound;
    }
    return IsTransientSharingError(error) ? ReadOutcome::kTransient : ReadOutcome::kFailed;
  }

  char buffer[4096];
  for (;;) {
    DWORD read = 0;
    if (::ReadFile(handle, buffer, static_cast<DWORD>(sizeof(buffer)), &read, nullptr) == FALSE) {
      const DWORD error = ::GetLastError();
      ::CloseHandle(handle);
      return IsTransientSharingError(error) ? ReadOutcome::kTransient : ReadOutcome::kFailed;
    }
    if (read == 0) {
      break;
    }
    out->append(buffer, read);
  }
  ::CloseHandle(handle);
  return ReadOutcome::kOk;
#else
  // POSIX：rename 对读者是原子的（名字上永远解析得到旧的或新的完整文件），
  // 没有 Windows 那种瞬时共享窗口，所以这里不需要 kTransient。
  std::error_code error;
  const bool exists = fs::exists(path, error);
  if (error) {
    return ReadOutcome::kFailed;
  }
  if (!exists) {
    return ReadOutcome::kNotFound;
  }

  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return ReadOutcome::kFailed;
  }
  out->assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
  if (input.bad()) {
    return ReadOutcome::kFailed;
  }
  return ReadOutcome::kOk;
#endif
}

#if defined(_WIN32)

// MinGW 的 windows.h 默认按 _WIN32_WINNT=0x0601 裁剪，FileRenameInfoEx 与
// FILE_RENAME_INFO.Flags 都不在声明里；MSVC 的 SDK 头里两样都有。这两个值从
// Windows 10 RS1 起就没变过，所以按宏开关会得到两套定义——这里写死同一份。
constexpr FILE_INFO_BY_HANDLE_CLASS kFileRenameInfoEx =
    static_cast<FILE_INFO_BY_HANDLE_CLASS>(22);
constexpr DWORD kFileRenameFlagReplaceIfExists = 0x00000001;
constexpr DWORD kFileRenameFlagPosixSemantics = 0x00000002;

struct RenameInfoEx {
  DWORD Flags;
  HANDLE RootDirectory;
  DWORD FileNameLength;
  wchar_t FileName[1];
};

// 原子替换目标文件。三种做法的实测差异（2026-12-01，本机 NTFS）：
//   fs::rename → MoveFileExW(REPLACE_EXISTING)：目标只要被任何句柄打开就返回
//     ERROR_ACCESS_DENIED(5)，读者带了 FILE_SHARE_DELETE 也一样；
//   ReplaceFileW：尊重 FILE_SHARE_DELETE，但替换期间**目标名会短暂消失**，读者拿到
//     ERROR_FILE_NOT_FOUND——对 pin 来说那等于「没有记录」，不能接受；
//   FileRenameInfoEx + POSIX 语义：名字上永远解析得到旧的或新的完整文件，既不阻塞读者，
//     也不被读者阻塞。选它。
Status ReplaceAtomically(const std::string& temp_path, const std::string& path) {
  std::wstring wide_temp;
  std::wstring wide_path;
  if (!Utf8ToWide(temp_path, &wide_temp) || !Utf8ToWide(path, &wide_path)) {
    return Status::InvalidArgument;
  }
  for (int attempt = 0; attempt < kTransientAttempts; ++attempt) {
    if (attempt != 0) {
      std::this_thread::sleep_for(kTransientBackoff * attempt);
    }
    const HANDLE handle =
        ::CreateFileW(wide_temp.c_str(), DELETE | SYNCHRONIZE,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
      return Status::IoError;
    }

    // FILE_RENAME_INFO 是变长结构（头 + 目标名），按字节数分配。
    const std::size_t bytes = sizeof(RenameInfoEx) + wide_path.size() * sizeof(wchar_t);
    std::vector<char> buffer(bytes, '\0');
    auto* info = reinterpret_cast<RenameInfoEx*>(buffer.data());
    info->Flags = kFileRenameFlagReplaceIfExists | kFileRenameFlagPosixSemantics;
    info->RootDirectory = nullptr;
    info->FileNameLength = static_cast<DWORD>(wide_path.size() * sizeof(wchar_t));
    std::memcpy(info->FileName, wide_path.data(), info->FileNameLength);

    const BOOL applied = ::SetFileInformationByHandle(handle, kFileRenameInfoEx, info,
                                                      static_cast<DWORD>(bytes));
    const DWORD error = applied != FALSE ? 0 : ::GetLastError();
    ::CloseHandle(handle);
    if (error == 0) {
      return Status::Ok;
    }
    if (error == ERROR_INVALID_PARAMETER) {
      // Windows 10 RS1 之前没有这个语义。退回 MoveFileExW：那里没有 POSIX 语义，
      // 读者可能撞上瞬时共享冲突，由 ReadWholeFile 的有界重试兜住。
      return ::MoveFileExW(wide_temp.c_str(), wide_path.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE
                 ? Status::Ok
                 : Status::IoError;
    }
    if (!IsTransientSharingError(error)) {
      return Status::IoError;
    }
  }
  return Status::IoError;
}

#endif  // _WIN32

}  // namespace

Status ReadWholeFile(const std::string& path, std::string* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  out->clear();
  ReadOutcome outcome = ReadOutcome::kFailed;
  for (int attempt = 0; attempt < kTransientAttempts; ++attempt) {
    if (attempt != 0) {
      std::this_thread::sleep_for(kTransientBackoff * attempt);
    }
    outcome = ReadWholeFileOnce(path, out);
    if (outcome == ReadOutcome::kOk) {
      return Status::Ok;
    }
    out->clear();  // 重试前必须清掉上一次的半截内容
    if (outcome == ReadOutcome::kFailed) {
      return Status::IoError;
    }
  }
  // 重试耗尽才报：名字仍为空 → NotFound，仍打不开 → IoError。两者都不静默。
  return outcome == ReadOutcome::kNotFound ? Status::NotFound : Status::IoError;
}

Status WriteFileAtomically(const std::string& path, std::string_view content) {
  if (path.empty()) {
    return Status::InvalidArgument;
  }
  const std::string temp_path = MakeTempPath(path);
  if (temp_path.empty()) {
    return Status::IoError;
  }

#if defined(_WIN32)
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  const Status built = BuildRestrictedDescriptor(&descriptor);
  if (!IsOk(built)) {
    return built;
  }
  std::wstring wide_temp;
  if (!Utf8ToWide(temp_path, &wide_temp)) {
    ::LocalFree(descriptor);
    return Status::InvalidArgument;
  }
  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.lpSecurityDescriptor = descriptor;
  attributes.bInheritHandle = FALSE;
  // CREATE_NEW = O_CREAT|O_EXCL：不复用/截断别人预建的同名临时文件。
  const HANDLE handle = ::CreateFileW(wide_temp.c_str(), GENERIC_WRITE, 0, &attributes, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
  ::LocalFree(descriptor);
  if (handle == INVALID_HANDLE_VALUE) {
    return Status::IoError;
  }
  bool write_ok = true;
  std::size_t offset = 0;
  while (offset < content.size()) {
    const std::size_t remaining = content.size() - offset;
    const DWORD chunk = static_cast<DWORD>(remaining > (1u << 20) ? (1u << 20) : remaining);
    DWORD written = 0;
    if (::WriteFile(handle, content.data() + offset, chunk, &written, nullptr) == FALSE ||
        written == 0) {
      write_ok = false;
      break;
    }
    offset += written;
  }
  if (::CloseHandle(handle) == FALSE) {
    write_ok = false;
  }
  if (!write_ok) {
    RemoveQuietly(temp_path);
    return Status::IoError;
  }

  const Status replaced = ReplaceAtomically(temp_path, path);
#else
  // POSIX：临时文件**创建时**就是 0600（O_CREAT|O_EXCL + mode 0600）。旧实现先用
  // std::ofstream 按 umask 建出 0644/0666、写完才 chmod，这中间进程崩掉（或被杀）就留下
  // 一份同机其他用户可读的 .tmp-*（verifier/pin/host_settings 的明文，NYCD-350 F-04）。
  // O_EXCL 同时保证不会复用/截断别人预建的同名临时文件；O_NOFOLLOW 拒绝符号链接。
  const int flags = O_WRONLY | O_CREAT | O_EXCL
#ifdef O_NOFOLLOW
                    | O_NOFOLLOW
#endif
      ;
  const int fd = ::open(temp_path.c_str(), flags, S_IRUSR | S_IWUSR);
  if (fd < 0) {
    return Status::IoError;
  }
  // 创建 mode 会被 umask 再削一遍；显式 fchmod 保证无论 umask 多怪都恰好 0600，
  // 且发生在任何字节落盘之前。
  if (::fchmod(fd, S_IRUSR | S_IWUSR) != 0) {
    ::close(fd);
    RemoveQuietly(temp_path);
    return Status::IoError;
  }
  bool write_ok = true;
  std::size_t offset = 0;
  while (offset < content.size()) {
    const ssize_t written = ::write(fd, content.data() + offset, content.size() - offset);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      write_ok = false;
      break;
    }
    if (written == 0) {
      write_ok = false;
      break;
    }
    offset += static_cast<std::size_t>(written);
  }
  if (::close(fd) != 0) {
    write_ok = false;
  }
  if (!write_ok) {
    RemoveQuietly(temp_path);
    return Status::IoError;
  }
  std::error_code error;
  fs::rename(temp_path, path, error);
  const Status replaced = error ? Status::IoError : Status::Ok;
#endif
  if (!IsOk(replaced)) {
    RemoveQuietly(temp_path);
  }
  return replaced;
}

FileLock::~FileLock() { Release(); }

Status FileLock::Acquire(const std::string& target_path, std::uint32_t timeout_ms) {
  if (held_ || target_path.empty()) {
    return Status::InvalidArgument;
  }
  lock_path_ = target_path + ".lock";

  // create_directory 的错误码判不出失败原因：「同名目录正在被删除」与真正的权限故障
  // 同为 ACCESS_DENIED（实测 240000 次 create/remove 竞争中，名字已不在的失败有
  // ec=0 / EEXIST / EACCES 三种形态）。所以持久性故障在这里一次性判掉，
  // 循环里只认名字的状态。代价：父目录存在但拒绝创建（罕见配置问题）会走成
  // 等锁超时的 Busy 而不是 IoError——调用方两种情况都要报错，不静默。
  const fs::path parent = fs::path(lock_path_).parent_path();
  if (!parent.empty()) {
    std::error_code parent_error;
    if (!fs::is_directory(parent, parent_error)) {
      return Status::IoError;
    }
  }

  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  for (;;) {
    // ec 版不抛异常；失败原因不可信（见上），这里只关心「有没有建成」。
    std::error_code error;
    if (fs::create_directory(lock_path_, error)) {
      held_ = true;
      return Status::Ok;
    }

    // 只有一种情况是 IO 故障：锁名被一个非目录占着（重试不会好转）。
    // 名字在且是目录 = 别人持锁；名字不在 = 持锁者刚好在 create 与 stat 之间释放了，
    // 这是竞争，必须继续轮询——上抛 IoError 正是并发首连偶发失败的来源。
    std::error_code status_error;
    const fs::file_status current = fs::symlink_status(lock_path_, status_error);
    if (!status_error && fs::exists(current) && !fs::is_directory(current)) {
      return Status::IoError;
    }

    std::error_code time_error;
    const fs::file_time_type stamp = fs::last_write_time(lock_path_, time_error);
    if (!time_error) {
      const auto age = fs::file_time_type::clock::now() - stamp;
      if (age > std::chrono::milliseconds(kStaleLockAgeMs)) {
        RemoveQuietly(lock_path_);  // 崩溃残留：只删空目录，失败也无妨
      }
    }

    if (std::chrono::steady_clock::now() >= deadline) {
      return Status::Busy;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

void FileLock::Release() {
  if (!held_) {
    return;
  }
  RemoveQuietly(lock_path_);
  held_ = false;
}

}  // namespace crypto
}  // namespace nycdesk
