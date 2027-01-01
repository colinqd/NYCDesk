// 本用户的标准目录（下载目录）。与 app_data_directory.hpp 同一条分工：
// 读平台环境变量/已知位置属于平台层，common 不碰平台头，也不做 ANSI/宽字符的猜测。
//
// 为什么需要它：文件互传的落盘目录默认是「用户的下载目录 + NYCDesk」。用 getenv("USERPROFILE")
// 在 common 里拼路径会走 ANSI 代码页，中文用户名会被读成带 '?' 的串，文件写到一个谁也找不到
// 的地方（host_settings.hpp 的注释里记过同一条教训）。
//
// 返回空串 = 这台机器上拿不到下载目录；调用方必须如实拒绝这次传输（file_reject
// reason=Unsupported），绝不退化成"写到当前目录"。

#ifndef NYCDESK_PLATFORM_USER_DIRECTORIES_HPP_
#define NYCDESK_PLATFORM_USER_DIRECTORIES_HPP_

#include <string>

namespace nycdesk {
namespace platform {

// Windows：%USERPROFILE%\Downloads；Linux：$HOME/Downloads。不创建目录，也不检查存在。
std::string DefaultDownloadsDirectory();

// 本用户的主目录：Windows %USERPROFILE%；Linux $HOME。返回空串 = 拿不到。
// NYCD-512 起宿主文件浏览默认是整机根（空 --browse-root），不再用本函数当浏览默认根；
// DefaultDownloadsDirectory() 仍用它拼 Downloads（接收目录默认 <下载目录>/NYCDesk）。
std::string DefaultHomeDirectory();

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_PLATFORM_USER_DIRECTORIES_HPP_
