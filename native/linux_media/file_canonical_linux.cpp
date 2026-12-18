// 规范路径（Linux）：realpath(3)。设计口径（为什么不用 std::filesystem::canonical、
// 为什么名字必须已存在）见头文件。

#include "nycdesk/platform/file_canonical.hpp"

#include <cerrno>
#include <cstdlib>
#include <sys/stat.h>

namespace nycdesk {
namespace platform {

namespace {

// 三个 errno 来源（lstat / realpath / stat）共用一张表：同一件事在调用方看来必须只有
// 一种解释，分成三份迟早会漂。
Status MapErrno(int error) {
  switch (error) {
    case ENOENT:
    case ENOTDIR:
      return Status::NotFound;
    case EACCES:
    case EPERM:
      return Status::AccessDenied;
    default:
      return Status::IoError;
  }
}

}  // namespace

Status FinalPathOfExisting(const std::string& path, FinalPath* out) {
  if (out == nullptr || path.empty()) {
    return Status::InvalidArgument;
  }
  // lstat 问的是**目录项本身**（realpath 会跟随）：只有它能回答"这条是不是链接"。
  // 用 realpath 的返回值反推不行 —— 根在挂载点/符号链接下时，每个真实子目录的落点都
  // 与词法路径不同，那样推会把整棵树的目录判成链接。
  struct stat entry {};
  if (::lstat(path.c_str(), &entry) != 0) {
    return MapErrno(errno);
  }
  out->is_reparse = S_ISLNK(entry.st_mode);
  char* resolved = ::realpath(path.c_str(), nullptr);
  if (resolved == nullptr) {
    return MapErrno(errno);
  }
  struct stat info {};
  const int status = ::stat(resolved, &info);
  out->path = resolved;
  ::free(resolved);
  if (status != 0) {
    return MapErrno(errno);
  }
  out->is_dir = S_ISDIR(info.st_mode);
  out->is_regular = S_ISREG(info.st_mode);
  return Status::Ok;
}

}  // namespace platform
}  // namespace nycdesk
