// 服务控制命令的**纯逻辑**部分：参数解析 + 安装计划。
//
// 为什么把命令行拆出来做成可测的纯函数：安装/卸载要管理员权限，本机（开发机）不能为了
// 跑一条用例就提权；而「sc create 少了 binPath=」「failure 恢复动作写错」这类错误只有
// 在真装机时才暴露，装错的代价是服务起不来、且没人看得出为什么。拆出来之后，
// 安装计划可以在单测里逐条断言，真正执行时只负责把计划里的参数传给 sc.exe。

#ifndef NYCDESK_UNLOCK_CONTROL_HPP_
#define NYCDESK_UNLOCK_CONTROL_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/unlock/protocol.hpp"

namespace nycdesk {
namespace unlock {

// 服务名是安装/卸载/查询共用的唯一标识，写在一处。
inline constexpr const char* kServiceName = "NYCDeskInput";
inline constexpr const char* kServiceDisplayName = "NYCDesk Input Helper";
inline constexpr const char* kServiceDescription =
    "NYCDesk remote input helper (active desktop injection). Installed once by an administrator.";

enum class ControlCommand {
  Help,
  Invalid,
  // 服务端
  Install,
  Uninstall,
  Start,
  Stop,
  Query,
  Serve,
  // 助手进程入口（由服务在目标会话里拉起，参数只有会话号；口令走 stdin 管道）。
  Helper,
  // 宿主侧客户端（ctl）
  Ping,
  Key,
  Mouse,
  // 远程解锁服务的真状态查询 / 启停（客户端设置项与桌面端设置页都走这两条）。
  // 为什么在 ctl 上再开一对面而不是只留宿主内部接口：桌面端（Dart）不自己发管道帧，
  // 用子进程调 ctl 是最小面；诊断时人也需要一条命令行能看到同一份真值。
  Status,
  ServicePower,
  // 生成本会话的密钥文件。宿主进程自己会调 CreateSessionKey；这条给联调/诊断用，
  // 让「服务装好了但没人写过密钥」这个状态可以一条命令跨过去。
  Keygen,
};

struct ControlRequest {
  ControlCommand command{ControlCommand::Help};
  // 目标会话号。-1 = 由调用方按「当前控制台会话」解析（服务端/客户端都用这一条），
  // 显式给出时用于联调多会话机器。
  int session_id{-1};
  // 空 = 默认路径（%ProgramData%\NYCDesk\NYCDeskInput\session-<id>.key）。
  std::string key_path;
  // 仅 Serve：true = 前台控制台模式（不接 SCM）。
  bool console{false};
  // 仅 Install：要登记进 SCM 的可执行文件路径；空 = 当前进程映像路径。
  std::string exe_path;
  // 仅 Status：输出单行 JSON（给桌面端解析；人类读直接看文本）。
  bool json{false};
  // 仅 ServicePower：目标状态（true = 启动服务）。
  bool service_enabled{false};
  KeyEvent key;
  MouseEvent mouse;
  // command == Invalid 时的可读原因（直接给用户看，不复述用法全文）。
  std::string error;
};

// argv[0] 是程序名；service=true 时按服务端命令集解析，否则按 ctl 的客户端命令集。
// 未知命令 → Invalid 并填 error，**不猜一个默认动作**（猜成 serve 就等于敲错一个字母
// 让进程静默挂在那儿）。
ControlRequest ParseControlArgs(int argc, const char* const* argv, bool service);

// `sc.exe` 的参数计划（不含 "sc" 本身，逐条按顺序执行）。
// 用 `<vector<string>>` 而不是拼一整条命令行：路径里有空格时，拼串是最常见的安装失败原因。
std::vector<std::vector<std::string>> BuildInstallPlan(const std::string& exe_path);
// 服务已存在时的「改成现在该有的样子」：改 binPath + 确保自启（不重建、不删配置）。
std::vector<std::vector<std::string>> BuildUpgradePlan(const std::string& exe_path);
std::vector<std::vector<std::string>> BuildUninstallPlan();
std::vector<std::vector<std::string>> BuildStartPlan();
std::vector<std::vector<std::string>> BuildStopPlan();
std::vector<std::vector<std::string>> BuildQueryPlan();

// 用法文本（服务端与 ctl 各一份；只讲清参数，不讲实现）。
std::string ServiceUsage();
std::string ClientUsage();

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_CONTROL_HPP_
