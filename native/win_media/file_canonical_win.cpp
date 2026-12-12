// 规范路径（Windows）：CreateFileW + GetFinalPathNameByHandleW。设计口径（为什么不用
// std::filesystem::canonical）见头文件。

#include "nycdesk/platform/file_canonical.hpp"

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <filesystem>
#include <string>

namespace nycdesk {
namespace platform {

namespace {

Status MapWin32Error(DWORD error) {
  switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
      return Status::NotFound;
    case ERROR_ACCESS_DENIED:
      return Status::AccessDenied;
    default:
      return Status::IoError;
  }
}

// `\\?\C:\x` → `C:\x`；`\\?\UNC\server\share` → `\\server\share`。
// 为什么去掉前缀：后面要按路径分量做根内判定，前缀会让每一次比较都差一段，而且用户要看到
// 的是他能复制到资源管理器里的路径。
std::wstring StripVerbatimPrefix(const std::wstring& verbatim) {
  if (verbatim.rfind(L"\\\\?\\UNC\\", 0) == 0) {
    return L"\\\\" + verbatim.substr(8);
  }
  if (verbatim.rfind(L"\\\\?\\", 0) == 0) {
    return verbatim.substr(4);
  }
  return verbatim;
}

}  // namespace

Status FinalPathOfExisting(const std::string& path, FinalPath* out) {
  if (out == nullptr || path.empty()) {
    return Status::InvalidArgument;
  }
  const std::filesystem::path native = std::filesystem::u8path(path);
  // FILE_FLAG_BACKUP_SEMANTICS 是能"打开目录"的唯一开关（目录不是文件，没有它一律拒绝）。
  // 访问权只申请 FILE_READ_ATTRIBUTES：解析路径不需要读内容，也不该因此要求读权限。
  HANDLE handle = ::CreateFileW(native.c_str(), FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return MapWin32Error(::GetLastError());
  }
  BY_HANDLE_FILE_INFORMATION info{};
  const BOOL have_info = ::GetFileInformationByHandle(handle, &info);
  // 32768 = 长路径上限（GetFinalPathNameByHandleW 的最大返回长度，含 NUL）。
  std::wstring buffer(32768, L'\0');
  const DWORD written =
      ::GetFinalPathNameByHandleW(handle, buffer.data(), static_cast<DWORD>(buffer.size()), 0);
  ::CloseHandle(handle);
  if (!have_info) {
    return Status::IoError;
  }
  if (written == 0 || written >= buffer.size()) {
    return Status::IoError;
  }
  out->path = std::filesystem::path(StripVerbatimPrefix(buffer.substr(0, written))).u8string();
  out->is_dir = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  out->is_regular = !out->is_dir && (info.dwFileAttributes & FILE_ATTRIBUTE_DEVICE) == 0;
  return Status::Ok;
}

}  // namespace platform
}  // namespace nycdesk

#endif  // defined(_WIN32)
