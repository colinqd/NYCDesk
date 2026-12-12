// 用户主目录与下载目录（Linux）：$HOME 与 $HOME/Downloads。设计口径见头文件。

#include "nycdesk/platform/user_directories.hpp"

#include <cstdlib>

namespace nycdesk {
namespace platform {

std::string DefaultHomeDirectory() {
  const char* home = std::getenv("HOME");
  if (home == nullptr || home[0] == '\0') {
    return std::string();
  }
  return std::string(home);
}

std::string DefaultDownloadsDirectory() {
  std::string directory = DefaultHomeDirectory();
  if (directory.empty()) {
    return std::string();
  }
  if (directory.back() == '/') {
    return directory + "Downloads";
  }
  return directory + "/Downloads";
}

}  // namespace platform
}  // namespace nycdesk
