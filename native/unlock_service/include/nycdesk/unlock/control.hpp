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
  // 锁屏画面助手入口（由服务在目标会话里拉起；token/矩形/帧率在命令行，口令不经过它）。
  LockScreenHelper,
  // 宿主侧客户端（ctl）
  Ping,
  Key,
  Mouse,
  // 远程解锁服务的真状态查询 / 启停（客户端设置项与桌面端设置页都走这两条）。
  // 为什么在 ctl 上再开一对面而不是只留宿主内部接口：桌面端（Dart）不自己发管道帧，
  // 用子进程调 ctl 是最小面；诊断时人也需要一条命令行能看到同一份真值。
  Status,
  ServicePower,
  // 自动解锁（功能 2）的开关与状态。开关只改凭据文件里的 enabled 位，**不删密文**：
  // 关掉再打开不该要求用户重新做一次远程解锁学习（用户 2026-12-19 口径）。
  AutoUnlockStatus,
  AutoUnlockOn,
  AutoUnlockOff,
  // 清除已学密码（用户改了 Windows 口令之后的唯一补救入口）。删凭据与 stale 标记，
  // 学习闸门随之重新打开（enabled 位不在了，所以设置页要重新打开开关再手动解锁一次）。
  AutoUnlockForget,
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
  // 仅 AutoUnlockOn/Off：目标开关值（与 command 同义，解析后仍显式带上，免得两个字段打架）。
  bool auto_unlock_enabled{false};
  // 仅 Helper：只诊断不注入（`helper --session N --diag`）。真机复现一次锁屏很贵，
  // 这条入口让「现场证据」可以在注入之前单独取一次。
  bool unlock_probe{false};
  KeyEvent key;
  MouseEvent mouse;
  // 仅 LockScreenHelper：服务生成的 16 位令牌与要共享的源矩形。
  std::string lock_token;
  LockScreenStart lock_target;
  // command == Invalid 时的可读原因（直接给用户看，不复述用法全文）。
  std::string error;
};

// argv[0] 是程序名；service=true 时按服务端命令集解析，否则按 ctl 的客户端命令集。
// 未知命令 → Invalid 并填 error，**不猜一个默认动作**（猜成 serve 就等于敲错一个字母
// 让进程静默挂在那儿）。
ControlRequest ParseControlArgs(int argc, const char* const* argv, bool service);

// 安装布局：**服务必须从管理员可写、普通用户不可写的目录被 SYSTEM 拉起**。
// 按构建目录里的 exe 登记 binPath 时，任何能写那个目录的人（开发机上的用户自己、
// 共享目录上的同事）换掉这个文件，下一次开机就是 SYSTEM 执行它 —— 那是一条默认开启的
// 注入后门，而它看起来只是「装了个服务」。
struct InstallLayout {
  std::string directory;    // <ProgramFiles>\NYCDesk\unlock
  std::string service_exe;  // directory\nycdesk_unlock_service.exe（SCM 的 binPath）
  std::string ctl_exe;      // directory\nycdesk_unlock_ctl.exe（宿主/设置页调用的诊断入口）
};

// 一次安装里的一条复制：source 是安装器所在目录里的那份，target 是安装目录里的落点。
struct InstallFiles {
  std::string source;
  std::string target;
};

// 这一次 install 属于哪一种。日志与用例都读它：从 sc 计划里反推「是不是迁移」会
// 把「计划没变但意图变了」这种情况藏起来。
enum class InstallAction : std::uint8_t {
  // 服务不在 SCM 里：create。
  Fresh = 0,
  // 服务在，且登记着一个**不同**的 binPath（旧构建目录、旧安装路径）：要把它迁到安装目录。
  Migrate = 1,
  // 服务在，登记的已经是安装目录那份（或登记路径查不到）：把 binPath/自启幂等地写回一遍。
  Repair = 2,
};
const char* InstallActionName(InstallAction action) noexcept;

// 一次安装要做的全部动作：先复制（copies），再登记（sc）。执行顺序就是这个顺序。
struct FullInstallPlan {
  InstallLayout layout;
  std::vector<InstallFiles> copies;
  std::vector<std::vector<std::string>> sc;
  InstallAction action{InstallAction::Fresh};
  // 迁移前 SCM 里登记着的 binPath（空 = 服务不在，或查不到）。
  std::string registered_bin_path;
  // 装完之后 SCM 里应当登记的路径：永远是安装目录里的那份。
  std::string final_bin_path;
};

InstallLayout BuildInstallLayout(const std::string& program_files_dir);
// already_installed = 服务已在 SCM 里；registered_bin_path = 它此刻登记的 binPath
// （空 = 查不到）。已存在时一律走「改成这台机器现在该有的样子」（换 binPath + 确保自启），
// 落点仍然是安装目录，不是安装器所在目录；登记路径与落点不同的那次要记成 Migrate，
// 因为它是「把服务从旧位置搬过来」，不是「已是该版本所以跳过」（NYCD-155）。
FullInstallPlan BuildFullInstallPlan(const std::string& installer_exe_path,
                                     const std::string& program_files_dir, bool already_installed,
                                     const std::string& registered_bin_path);
// 路径所在的目录（按 \ 与 / 两种分隔符切）。没有分隔符时返回空串——不猜「当前目录」。
std::string DirectoryOf(const std::string& path);
// 两个路径是否指同一个文件（sc 存下来的 binPath 可能带引号、斜杠方向与大小写都不同）。
// 空串表示「不知道」，一律不算相同：宁可多写一次 sc config，也不要把未知当成已知。
bool SamePath(const std::string& left, const std::string& right);
// 逐级建目录时要创建的每一级（**不含**根），最后一级就是 directory 本身：
// "C:\a\NYCDesk\unlock" → {"C:\a", "C:\a\NYCDesk", "C:\a\NYCDesk\unlock"}。
// 为什么返回整条链而不是让调用方自己拼：%ProgramFiles%\NYCDesk 本身在多数机器上不存在，
// 单层 CreateDirectoryW 会返回 ERROR_PATH_NOT_FOUND（NYCD-155 的根因）。
// 不是带盘符/UNC 的绝对路径时返回空——相对路径不猜「当前目录」。
std::vector<std::string> DirectoryLevels(const std::string& directory);

// 会话内助手的投放参数。口令**不在**这里：进程列表对全机可见，口令只经匿名管道
// （见 helper_win.cpp）；这里只决定「哪个 exe、在哪个会话、挂在哪个桌面」。
struct HelperLaunch {
  // "<exe>" helper --session <n>（CreateProcessAsUser 的 lpCommandLine）
  std::string command_line;
  // STARTUPINFO::lpDesktop。空 = 让子进程继承父进程的窗口站/桌面。
  std::string desktop;
  int session_id{-1};
};

// `sc.exe` 的参数计划（不含 "sc" 本身，逐条按顺序执行）。
// 用 `<vector<string>>` 而不是拼一整条命令行：路径里有空格时，拼串是最常见的安装失败原因。
HelperLaunch BuildHelperLaunch(const std::string& exe_path, int session_id,
                               const std::string& share_token);

// 当前锁屏共享的令牌（服务进程内单实例：一次只允许一条锁屏共享）。
//
// 为什么要有它：解锁助手要打开 `Global\NYCDeskLock-<token>-mem` 读最后一帧 ——
// 安全桌面上 DDA 是独占的，共享助手占着那一路，解锁助手自己采不到画面
// （`DXGI_ERROR_UNSUPPORTED`），而 PrintWindow/BitBlt 在安全桌面上全黑。
// 令牌由服务在 `StartLockScreen` 时拿到，投放解锁助手时带过去。
void SetCurrentLockShareToken(const std::string& token);
std::string CurrentLockShareToken();
// 锁屏画面助手的投放参数：会话号 + 令牌 + 源矩形 + 帧率。桌面同样是 winsta0\default
// （助手先落在交互窗口站，再自己 OpenInputDesktop 切到 Winlogon）。
HelperLaunch BuildLockScreenHelperLaunch(const std::string& exe_path, int session_id,
                                         const std::string& token, const LockScreenStart& target);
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
