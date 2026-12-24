// OS 级文件操作实现（见头文件）。与 crypto/secure_file.cpp 同属「没有平台中立实现」
// 的那一类 TU：打开语义、错误码分类、原子性都由内核决定。

#include "nycdesk/platform/file_ops.hpp"

#include <atomic>
#include <cstdio>
#include <filesystem>

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX  // MinGW 的 c++config.h 已预定义；MSVC 需要显式关掉 min/max 宏
#define NOMINMAX
#endif
#include <windows.h>

#include <fcntl.h>
#include <io.h>

#else

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/syscall.h>
#endif

#endif

namespace nycdesk {
namespace platform {
namespace {

#if defined(_WIN32)

// Win32 错误码 → Status。default 落 IoError 是**故意的**：认不出来的错误宁可报
// 「I/O 出错」，也绝不退回 NotFound——两个方向的折叠代价不对称（见头文件契约）。
Status ClassifyWin32(DWORD error) {
  switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
      return Status::NotFound;
    case ERROR_ACCESS_DENIED:
    case ERROR_WRITE_PROTECT:
      return Status::AccessDenied;
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
    case ERROR_DELETE_PENDING:
      return Status::Busy;
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS:
      return Status::AlreadyExists;
    case ERROR_NOT_SAME_DEVICE:
      return Status::CrossDevice;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
      return Status::DiskFull;
    default:
      return Status::IoError;
  }
}

// UTF-8 → UTF-16 交给 std::filesystem：Windows 上 path 内部就是宽字符，这是唯一
// 不需要自己处理代码页的转换点（host_settings.cpp 那条教训：ANSI 代码页会把非当前
// 代码页的用户名拼成错误路径）。
std::wstring ToWide(const std::string& path) { return std::filesystem::u8path(path).wstring(); }

#else

// errno → Status。ENOTDIR 归 NotFound：路径中段不是目录，这个嵌套名字确实不存在
// （与 POSIX bind/creat 的口径一致，也让「把文件当目录用」不会变成「权限问题」）。
Status ClassifyErrno(int error) {
  switch (error) {
    case ENOENT:
    case ENOTDIR:
      return Status::NotFound;
    case EACCES:
    case EPERM:
    case EROFS:
      return Status::AccessDenied;
    case EBUSY:
    case ETXTBSY:
    case EAGAIN:
      return Status::Busy;
    case EEXIST:
      return Status::AlreadyExists;
    case EXDEV:
      return Status::CrossDevice;
    case ENOSPC:
      return Status::DiskFull;
    default:
      return Status::IoError;
  }
}

#ifndef RENAME_NOREPLACE
// 旧 glibc 的 <stdio.h> 只在 _GNU_SOURCE 下给这个标志；值是内核 UAPI 的常量。
#define RENAME_NOREPLACE (1 << 0)
#endif

// renameat2(RENAME_NOREPLACE) 的能力探测结果。要记住的只有 **ENOSYS**：旧内核没有这个
// syscall，它对整台机器的所有文件系统是同一个事实，试一次就够。
// EINVAL（这个文件系统不认这个标志）**不记全局**：它只描述**这一个挂载点**，记成全局会
// 让同一台机器上支持它的文件系统（ext4/tmpfs）跟着退化到有窗口的那条路 —— 为一个老盘
// 牺牲别的盘的原子性不值。代价是老盘上每次目录改名都白试一次系统调用，比 rename 本身便宜。
constexpr int kNoReplaceUntried = 0;
constexpr int kNoReplaceKernel = 1;
constexpr int kNoReplaceNoSyscall = 2;

[[maybe_unused]] std::atomic<int> g_rename_no_replace{kNoReplaceUntried};

// rename(2) 恒替换，「目标存在即失败」只能由内核原语给出（下面两条的先后就是优先级）：
//   1. renameat2(..., RENAME_NOREPLACE)：判存在与改名在同一次系统调用里完成（Linux ≥ 3.15）。
//      直接走 syscall 而不是 glibc 的包装函数：包装从 glibc 2.28 才有，为一个原语抬
//      全仓库的 libc 下限不值。
//   2. 退化：lstat 判目标不存在 → rename。中间**确实有窗口** —— 并发下目标可能恰好在这一刻
//      被建出来，rename 就会把它换掉。写在这里而不是藏起来：这是拿不到内核原语时唯一的选择；
//      调用方（FileManager::MoveEntry）此前已经判过一次存在，窗口只在并发改名时才会被踩到，
//      而普通文件根本不走这条路（见 MoveFileNoReplace 里的 link()+unlink()）。
Status RenameNoReplace(const std::string& from, const std::string& to) {
#if defined(__linux__) && defined(SYS_renameat2)
  if (g_rename_no_replace.load(std::memory_order_relaxed) != kNoReplaceNoSyscall) {
    if (::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(),
                  RENAME_NOREPLACE) == 0) {
      g_rename_no_replace.store(kNoReplaceKernel, std::memory_order_relaxed);
      return Status::Ok;
    }
    const int error = errno;
    if (error == ENOSYS) {
      g_rename_no_replace.store(kNoReplaceNoSyscall, std::memory_order_relaxed);
    } else if (error != EINVAL) {
      return ClassifyErrno(error);
    }
    // EINVAL = 这个挂载点不认这个标志：这一次走下面的退化路径，下个挂载点照常再试。
  }
#endif
  struct ::stat target {};
  if (::lstat(to.c_str(), &target) == 0) {
    return Status::AlreadyExists;
  }
  const int probe = errno;
  if (probe != ENOENT && probe != ENOTDIR) {
    return ClassifyErrno(probe);
  }
  if (::rename(from.c_str(), to.c_str()) != 0) {
    return ClassifyErrno(errno);
  }
  return Status::Ok;
}

#endif

}  // namespace

#if !defined(_WIN32)
namespace detail {

bool RenameNoReplaceKernelPathEnabled() {
#if defined(__linux__) && defined(SYS_renameat2)
  return g_rename_no_replace.load(std::memory_order_relaxed) != kNoReplaceNoSyscall;
#else
  return false;
#endif
}

}  // namespace detail
#endif

Status StatusFromErrorCode(const std::error_code& error) {
  if (!error) {
    return Status::Ok;
  }
#if defined(_WIN32)
  if (error.category() == std::system_category()) {
    return ClassifyWin32(static_cast<DWORD>(error.value()));
  }
#endif
  if (error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory) {
    return Status::NotFound;
  }
  if (error == std::errc::permission_denied || error == std::errc::operation_not_permitted ||
      error == std::errc::read_only_file_system) {
    return Status::AccessDenied;
  }
  if (error == std::errc::device_or_resource_busy || error == std::errc::resource_unavailable_try_again) {
    return Status::Busy;
  }
  if (error == std::errc::file_exists) {
    return Status::AlreadyExists;
  }
  if (error == std::errc::cross_device_link) {
    return Status::CrossDevice;
  }
  if (error == std::errc::no_space_on_device) {
    return Status::DiskFull;
  }
  return Status::IoError;
}

Status QueryPathInfo(const std::string& path, PathInfo* info) {
  if (info == nullptr) {
    return Status::InvalidArgument;
  }
  *info = PathInfo{};
#if defined(_WIN32)
  // GetFileAttributesExW 对符号链接报的是**链接本身**；为了与 file_list 的"按目标类型报"
  // 一致，先打开目标句柄。这里用 std::filesystem 的 status() 跟随链接，再由同一个
  // std::error_code 分类器报失败 —— 它不用于「判断存在」（那是 file_ops 存在的理由），
  // 只用于「已经确定要查的这条路」，失败会如实带原因。
  std::error_code error;
  const std::filesystem::file_status status = std::filesystem::status(ToWide(path), error);
  if (error) {
    return StatusFromErrorCode(error);
  }
  info->is_dir = std::filesystem::is_directory(status);
  info->is_regular = std::filesystem::is_regular_file(status);
  if (!info->is_dir) {
    const std::uintmax_t size = std::filesystem::file_size(ToWide(path), error);
    if (!error) {
      info->size = static_cast<std::uint64_t>(size);
    } else {
      return StatusFromErrorCode(error);
    }
  }
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (::GetFileAttributesExW(ToWide(path).c_str(), GetFileExInfoStandard, &data) != FALSE) {
    ULARGE_INTEGER stamp{};
    stamp.LowPart = data.ftLastWriteTime.dwLowDateTime;
    stamp.HighPart = data.ftLastWriteTime.dwHighDateTime;
    // FILETIME 是 1601 起的 100ns；Unix 纪元差 116444736000000000 个 100ns。
    constexpr std::uint64_t kUnixEpoch100ns = 116444736000000000ull;
    if (stamp.QuadPart > kUnixEpoch100ns) {
      info->mtime_ms = (stamp.QuadPart - kUnixEpoch100ns) / 10000ull;
    }
  }
  return Status::Ok;
#else
  struct ::stat status {};
  if (::stat(path.c_str(), &status) != 0) {
    return ClassifyErrno(errno);
  }
  info->is_dir = S_ISDIR(status.st_mode);
  info->is_regular = S_ISREG(status.st_mode);
  info->size = info->is_dir ? 0 : static_cast<std::uint64_t>(status.st_size);
  info->mtime_ms = static_cast<std::uint64_t>(status.st_mtime) * 1000ull +
                   static_cast<std::uint64_t>(status.st_mtim.tv_nsec) / 1000000ull;
  return Status::Ok;
#endif
}

Status OpenFile(const std::string& path, FileOpenMode mode, std::FILE** file,
                std::uint64_t* size) {
  if (file == nullptr || size == nullptr) {
    return Status::InvalidArgument;
  }
  const bool read_write = mode == FileOpenMode::ReadWrite;

#if defined(_WIN32)
  const std::wstring wide = ToWide(path);
  if (wide.empty()) {
    return Status::InvalidArgument;
  }
  // 权限位：读写模式要 GENERIC_READ|WRITE（续传要从同一个句柄读回已有字节校验）。
  // 共享位：读写模式**不给 FILE_SHARE_DELETE**——我们正在往这个名字里写，别人
  // 把它删掉/换掉会让结尾的 rename 搬走一个我们没校验过的文件。
  const DWORD access = read_write ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ;
  const DWORD share = read_write ? (FILE_SHARE_READ | FILE_SHARE_WRITE)
                                 : (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
  // 读写模式用 OPEN_ALWAYS：不存在则创建、存在则**保留内容**。这正是「续传」，
  // 而 CREATE_ALWAYS/TRUNCATE_EXISTING 会把上一轮的进度抹掉。
  const DWORD disposition = read_write ? OPEN_ALWAYS : OPEN_EXISTING;
  HANDLE handle = ::CreateFileW(wide.c_str(), access, share, nullptr, disposition,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return ClassifyWin32(::GetLastError());
  }
  LARGE_INTEGER length{};
  if (::GetFileSizeEx(handle, &length) == FALSE) {
    const DWORD error = ::GetLastError();
    ::CloseHandle(handle);
    return ClassifyWin32(error);
  }
  // _open_osfhandle 接管句柄的所有权：后面的 _close/fclose 就是 CloseHandle。
  const int descriptor =
      ::_open_osfhandle(reinterpret_cast<intptr_t>(handle), (read_write ? _O_RDWR : _O_RDONLY) |
                                                               _O_BINARY);
  if (descriptor == -1) {
    ::CloseHandle(handle);
    return Status::IoError;
  }
  std::FILE* stream = ::_fdopen(descriptor, read_write ? "r+b" : "rb");
  if (stream == nullptr) {
    ::_close(descriptor);
    return Status::IoError;
  }
  if (read_write && ::_fseeki64(stream, static_cast<__int64>(length.QuadPart), SEEK_SET) != 0) {
    std::fclose(stream);
    return Status::IoError;
  }
  *size = static_cast<std::uint64_t>(length.QuadPart);
  *file = stream;
  return Status::Ok;

#else

  const int descriptor = ::open(path.c_str(), read_write ? (O_RDWR | O_CREAT) : O_RDONLY, 0666);
  if (descriptor < 0) {
    return ClassifyErrno(errno);
  }
  struct stat info {};
  if (::fstat(descriptor, &info) != 0) {
    const int error = errno;
    ::close(descriptor);
    return ClassifyErrno(error);
  }
  // 目录不是文件：POSIX 允许 open(dir) 成功，Windows 的 CreateFileW 直接拒绝。
  // 这里显式拒绝（IoError），否则调用方会以为自己拿到了一个文件，直到第一次读才炸。
  if (S_ISDIR(info.st_mode)) {
    ::close(descriptor);
    return Status::IoError;
  }
  std::FILE* stream = ::fdopen(descriptor, read_write ? "r+b" : "rb");
  if (stream == nullptr) {
    ::close(descriptor);
    return Status::IoError;
  }
  if (read_write && ::fseeko(stream, 0, SEEK_END) != 0) {
    std::fclose(stream);
    return Status::IoError;
  }
  *size = static_cast<std::uint64_t>(info.st_size);
  *file = stream;
  return Status::Ok;

#endif
}

Status QueryEntryInfo(const std::string& path, EntryInfo* info) {
  if (info == nullptr || path.empty()) {
    return Status::InvalidArgument;
  }
  *info = EntryInfo{};
#if defined(_WIN32)
  const std::wstring wide = ToWide(path);
  if (wide.empty()) {
    return Status::InvalidArgument;
  }
  // OPEN_REPARSE_POINT 打开的是目录项本身：悬空链接也能打开，且能问出 reparse tag。
  HANDLE handle = ::CreateFileW(wide.c_str(), FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    const DWORD error = ::GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ||
        error == ERROR_INVALID_NAME) {
      return Status::Ok;
    }
    return ClassifyWin32(error);
  }
  FILE_ATTRIBUTE_TAG_INFO tag{};
  const BOOL ok = ::GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag, sizeof(tag));
  ::CloseHandle(handle);
  if (!ok) {
    return Status::IoError;
  }
  info->exists = true;
  info->is_dir = (tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  info->is_reparse = (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
                     (tag.ReparseTag == IO_REPARSE_TAG_SYMLINK ||
                      tag.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT);
  return Status::Ok;
#else
  struct ::stat entry {};
  if (::lstat(path.c_str(), &entry) != 0) {
    const int error = errno;
    if (error == ENOENT || error == ENOTDIR) {
      return Status::Ok;
    }
    return ClassifyErrno(error);
  }
  info->exists = true;
  info->is_reparse = S_ISLNK(entry.st_mode);
  info->is_dir = S_ISDIR(entry.st_mode);
  return Status::Ok;
#endif
}

Status MoveFileNoReplace(const std::string& from, const std::string& to) {
#if defined(_WIN32)
  const std::wstring source = ToWide(from);
  const std::wstring target = ToWide(to);
  if (source.empty() || target.empty()) {
    return Status::InvalidArgument;
  }
  // 不带 MOVEFILE_REPLACE_EXISTING：目标已存在时内核直接失败（ERROR_ALREADY_EXISTS），
  // 源文件原地不动。这就是「名字是否空着」的原子答案。
  if (::MoveFileExW(source.c_str(), target.c_str(), 0) == FALSE) {
    return ClassifyWin32(::GetLastError());
  }
  return Status::Ok;
#else
  // 目录与符号链接必须先分类：POSIX 禁止对目录建硬链接（link(2) → EPERM），所以
  // 「link()+unlink() 实现不覆盖改名」在目录上 100% 失败 —— Linux 宿主上「重命名文件夹 /
  // 移动文件夹」因此永远是 FILE_ACCESS_DENIED，而本机的 Windows 车道看不见它
  // （那边走 MoveFileExW，本来就搬目录）。
  // 符号链接一起走 rename 还有一条理由：link(2) 是否跟随链接是**实现自定义**的
  // （Linux 不跟随，POSIX 文本允许跟随），跟随就是把链接的**目标**硬链接过来、再删掉链接
  // —— 一次「移动链接」变成了「复制目标」。
  struct ::stat source {};
  if (::lstat(from.c_str(), &source) != 0) {
    return ClassifyErrno(errno);
  }
  if (S_ISLNK(source.st_mode) || S_ISDIR(source.st_mode)) {
    return RenameNoReplace(from, to);
  }
  // 普通文件继续用 link()+unlink()：EEXIST 是**全 POSIX 都有的**原子「不覆盖」答案，
  // 不依赖 renameat2 的能力探测。代价是目标文件系统必须支持硬链接（ext4/tmpfs 都支持；
  // FAT 不支持，那种盘上会如实返回 IoError，而不是退回覆盖）。
  if (::link(from.c_str(), to.c_str()) != 0) {
    return ClassifyErrno(errno);
  }
  if (::unlink(from.c_str()) != 0) {
    // 链接已建立（两个名字指向同一份数据），删源名字失败只留下一个多余的名字，
    // 不丢数据——报 IoError 让调用方看见。
    return Status::IoError;
  }
  return Status::Ok;
#endif
}

}  // namespace platform
}  // namespace nycdesk
