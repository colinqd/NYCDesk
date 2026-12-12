// 规范路径（Linux）：realpath(3)。设计口径（为什么不用 std::filesystem::canonical、
// 为什么名字必须已存在）见头文件。

#include "nycdesk/platform/file_canonical.hpp"

#include <cerrno>
#include <cstdlib>
#include <sys/stat.h>

namespace nycdesk {
namespace platform {

Status FinalPathOfExisting(const std::string& path, FinalPath* out) {
  if (out == nullptr || path.empty()) {
    return Status::InvalidArgument;
  }
  char* resolved = ::realpath(path.c_str(), nullptr);
  if (resolved == nullptr) {
    switch (errno) {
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
  struct stat info {};
  const int status = ::stat(resolved, &info);
  out->path = resolved;
  ::free(resolved);
  if (status != 0) {
    return Status::IoError;
  }
  out->is_dir = S_ISDIR(info.st_mode);
  out->is_regular = S_ISREG(info.st_mode);
  return Status::Ok;
}

}  // namespace platform
}  // namespace nycdesk
