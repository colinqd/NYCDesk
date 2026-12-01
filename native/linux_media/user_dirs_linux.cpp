// 下载目录（Linux）：$HOME/Downloads。设计口径见头文件。

#include "nycdesk/platform/user_directories.hpp"

#include <cstdlib>

namespace nycdesk {
namespace platform {

std::string DefaultDownloadsDirectory() {
  const char* home = std::getenv("HOME");
  if (home == nullptr || home[0] == '\0') {
    return std::string();
  }
  std::string directory(home);
  if (directory.back() == '/') {
    return directory + "Downloads";
  }
  return directory + "/Downloads";
}

}  // namespace platform
}  // namespace nycdesk
