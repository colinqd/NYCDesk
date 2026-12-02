// OS 级文件操作实现（见头文件）。与 crypto/secure_file.cpp 同属「没有平台中立实现」
// 的那一类 TU：打开语义、错误码分类、原子性都由内核决定。

#include "nycdesk/platform/file_ops.hpp"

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
    default:
      return Status::IoError;
  }
}

#endif

}  // namespace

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
  // POSIX 的 rename(2) 恒替换，没有「不覆盖」模式（renameat2 的 RENAME_NOREPLACE 是
  // Linux 专有且旧内核没有）。link(2) 的 EEXIST 提供了同样的原子性：链接建成即"占住"
  // 这个名字，再删掉源名字。代价是目标文件系统必须支持硬链接（ext4/tmpfs 都支持；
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
