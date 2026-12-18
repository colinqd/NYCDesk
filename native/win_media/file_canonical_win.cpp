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

// 打开一个句柄。FILE_FLAG_BACKUP_SEMANTICS 是能"打开目录"的唯一开关（目录不是文件，
// 没有它一律拒绝）；访问权只申请 FILE_READ_ATTRIBUTES：解析路径不需要读内容，也不该因此
// 要求读权限。reparse=true 时打开的是**目录项本身**（不跟随链接），这是唯一能问出
// "这条是不是链接"的句柄。
HANDLE OpenEntry(const std::filesystem::path& native, bool reparse) {
  DWORD flags = FILE_FLAG_BACKUP_SEMANTICS;
  if (reparse) {
    flags |= FILE_FLAG_OPEN_REPARSE_POINT;
  }
  return ::CreateFileW(native.c_str(), FILE_READ_ATTRIBUTES,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                       OPEN_EXISTING, flags, nullptr);
}

// 从"跟随"的句柄里取落点与目标类型。
Status DescribeTarget(HANDLE handle, FinalPath* out) {
  FILE_ATTRIBUTE_TAG_INFO info{};
  if (::GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &info, sizeof(info)) == FALSE) {
    return Status::IoError;
  }
  // 32768 = 长路径上限（GetFinalPathNameByHandleW 的最大返回长度，含 NUL）。
  std::wstring buffer(32768, L'\0');
  const DWORD written =
      ::GetFinalPathNameByHandleW(handle, buffer.data(), static_cast<DWORD>(buffer.size()), 0);
  if (written == 0 || written >= buffer.size()) {
    return Status::IoError;
  }
  out->path = std::filesystem::path(StripVerbatimPrefix(buffer.substr(0, written))).u8string();
  out->is_dir = (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  out->is_regular = !out->is_dir && (info.FileAttributes & FILE_ATTRIBUTE_DEVICE) == 0;
  return Status::Ok;
}

}  // namespace

Status FinalPathOfExisting(const std::string& path, FinalPath* out) {
  if (out == nullptr || path.empty()) {
    return Status::InvalidArgument;
  }
  const std::filesystem::path native = std::filesystem::u8path(path);
  // 先打开目录项本身：只有它带得出 reparse tag。两条信息必须分开问 ——
  // 带 OPEN_REPARSE_POINT 的句柄在链接上只报链接自己（GetFinalPathNameByHandleW 返回
  // 链接路径），拿不到落点；不带的句柄反过来只报目标，看不出链接。
  HANDLE entry = OpenEntry(native, /*reparse=*/true);
  if (entry == INVALID_HANDLE_VALUE) {
    const DWORD error = ::GetLastError();
    // 有的重解析点（部分云占位/设备）不接受 OPEN_REPARSE_POINT 打开，退化为跟随再问一次：
    // 退化路径上 is_reparse 只能是 false，而这类目录项本来也不是链接。
    HANDLE followed = OpenEntry(native, /*reparse=*/false);
    if (followed == INVALID_HANDLE_VALUE) {
      return MapWin32Error(error);
    }
    const Status described = DescribeTarget(followed, out);
    ::CloseHandle(followed);
    return described;
  }
  FILE_ATTRIBUTE_TAG_INFO tag{};
  const BOOL have_tag =
      ::GetFileInformationByHandleEx(entry, FileAttributeTagInfo, &tag, sizeof(tag));
  if (!have_tag) {
    ::CloseHandle(entry);
    return Status::IoError;
  }
  const bool reparse = (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
  out->is_reparse = reparse && (tag.ReparseTag == IO_REPARSE_TAG_SYMLINK ||
                                tag.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT);
  if (!out->is_reparse) {
    // 99.99% 的条目走到这里：不带链接的目录项，"目录项本身"就是目标，一个句柄问完。
    // 云占位文件也在这里（reparse 位在、tag 不是链接）—— 它按普通文件被复制。
    const Status described = DescribeTarget(entry, out);
    ::CloseHandle(entry);
    return described;
  }
  ::CloseHandle(entry);
  // 链接：再拿一个跟随的句柄问落点与目标类型。
  HANDLE followed = OpenEntry(native, /*reparse=*/false);
  if (followed == INVALID_HANDLE_VALUE) {
    return MapWin32Error(::GetLastError());
  }
  const Status described = DescribeTarget(followed, out);
  ::CloseHandle(followed);
  return described;
}

}  // namespace platform
}  // namespace nycdesk

#endif  // defined(_WIN32)
