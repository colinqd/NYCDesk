// 下载目录（Windows）：%USERPROFILE%\Downloads。设计口径见头文件。
//
// 为什么不用 SHGetKnownFolderPath(FOLDERID_Downloads)：它会把「被重定向到 OneDrive/网络盘」
// 的用户也解析正确，但需要 shell32 与 KNOWNFOLDERID 头，而本功能只需要一个合理默认值——
// 用户可以随时用 --recv-dir 覆盖。用环境变量读 USERPROFILE 的代价是"重定向的下载目录"
// 这种情况会落到 C:\Users\<user>\Downloads\NYCDesk，不会写错别人的目录。

#include "nycdesk/platform/user_directories.hpp"

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <filesystem>

namespace nycdesk {
namespace platform {

std::string DefaultDownloadsDirectory() {
  const std::string home = DefaultHomeDirectory();
  if (home.empty()) {
    return std::string();
  }
  std::filesystem::path path = std::filesystem::u8path(home);
  path /= L"Downloads";
  // u8string() 走 UTF-8，与仓库里其它路径字符串同一口径（窄字符 ANSI 会把中文用户名弄坏）。
  return path.u8string();
}

std::string DefaultHomeDirectory() {
  wchar_t buffer[MAX_PATH] = {};
  const DWORD length = ::GetEnvironmentVariableW(L"USERPROFILE", buffer, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return std::string();
  }
  // u8string() 走 UTF-8：中文用户名在 ANSI 代码页下会被读成带 '?' 的串（同一条 NYCD-86 教训）。
  return std::filesystem::path(buffer).u8string();
}

}  // namespace platform
}  // namespace nycdesk

#endif  // defined(_WIN32)
