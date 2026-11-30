// 本用户的应用私有目录（`%LOCALAPPDATA%\NYCDesk` / `$XDG_CONFIG_HOME/nycdesk`）。
//
// 为什么声明在 common、实现在平台：它要读本机环境变量，而 common 不碰平台头。
// 调用方在这之上拼自己的文件名（身份目录、设置文件），所以本函数**不含**任何文件名 ——
// 平台层也因此不会出现 "json" 之类的格式字样（boundary 规则 ③）。
//
// 为什么不用 getenv 直接读：它走 ANSI 代码页，用户名里有非当前代码页的字符时
// （中文用户名 + 英文系统）会把路径读成带 '?' 的串，于是文件写到一个谁也找不到的地方。
//
// 返回空串 = 这台机器上拿不到私有目录，调用方必须如实告警
// （"本次生效但不持久化"），绝不退化成"写到当前目录"。

#ifndef NYCDESK_PLATFORM_APP_DATA_DIRECTORY_HPP_
#define NYCDESK_PLATFORM_APP_DATA_DIRECTORY_HPP_

#include <string>

namespace nycdesk {
namespace platform {

std::string DefaultAppDataDirectory();

}  // namespace platform
}  // namespace nycdesk

#endif  // NYCDESK_PLATFORM_APP_DATA_DIRECTORY_HPP_
