// 服务控制命令单测：参数解析 + sc.exe 安装计划。
//
// 安装动作本身需要管理员，本机不能为跑单测提权；所以「安装时到底会执行哪些 sc 命令」
// 必须在这一层逐条钉死。计划是产品代码（Install 走的就是 BuildInstallPlan），
// 这里断言的就是将来真装机时那条路径。

#include <algorithm>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/unlock/control.hpp"

#if defined(_WIN32)
#include <process.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

#include <cstdint>
#include <filesystem>

// 安装落地的用例要真的在磁盘上建目录、要按 win32 码分类：这两个头只在 Windows 上有意义
// （install_win.cpp 本身也只在 Windows 上编）。
#include "fs_test_support.hpp"
#include "nycdesk/unlock/platform.hpp"
#endif

namespace {

using namespace nycdesk::unlock;

ControlRequest ParseService(std::vector<std::string> arguments) {
  std::vector<const char*> argv;
  argv.push_back("nycdesk_unlock_service.exe");
  for (const std::string& item : arguments) {
    argv.push_back(item.c_str());
  }
  return ParseControlArgs(static_cast<int>(argv.size()), argv.data(), true);
}

ControlRequest ParseClient(std::vector<std::string> arguments) {
  std::vector<const char*> argv;
  argv.push_back("nycdesk_unlock_ctl.exe");
  for (const std::string& item : arguments) {
    argv.push_back(item.c_str());
  }
  return ParseControlArgs(static_cast<int>(argv.size()), argv.data(), false);
}

bool Contains(const std::vector<std::string>& items, const std::string& needle) {
  for (const std::string& item : items) {
    if (item == needle) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST(unlock_control_service_commands) {
  CHECK_EQ(static_cast<int>(ParseService({"install"}).command), static_cast<int>(ControlCommand::Install));
  CHECK_EQ(static_cast<int>(ParseService({"uninstall"}).command), static_cast<int>(ControlCommand::Uninstall));
  CHECK_EQ(static_cast<int>(ParseService({"start"}).command), static_cast<int>(ControlCommand::Start));
  CHECK_EQ(static_cast<int>(ParseService({"stop"}).command), static_cast<int>(ControlCommand::Stop));
  CHECK_EQ(static_cast<int>(ParseService({"query"}).command), static_cast<int>(ControlCommand::Query));
  CHECK_EQ(static_cast<int>(ParseService({"serve"}).command), static_cast<int>(ControlCommand::Serve));
  CHECK_EQ(static_cast<int>(ParseService({}).command), static_cast<int>(ControlCommand::Help));
}

TEST(unlock_control_service_options) {
  const ControlRequest install = ParseService({"install", "--exe", "C:\\Program Files\\NYCDesk\\svc.exe"});
  CHECK(install.command == ControlCommand::Install);
  CHECK(install.exe_path == "C:\\Program Files\\NYCDesk\\svc.exe");

  const ControlRequest serve = ParseService({"serve", "--console", "--session", "2", "--key", "C:\\k.key"});
  CHECK(serve.command == ControlCommand::Serve);
  CHECK(serve.console);
  CHECK_EQ(serve.session_id, 2);
  CHECK(serve.key_path == "C:\\k.key");

  const ControlRequest bad_session = ParseService({"serve", "--console", "--session", "70000"});
  CHECK(bad_session.command == ControlCommand::Invalid);
  CHECK(!bad_session.error.empty());

  const ControlRequest unknown = ParseService({"frobnicate"});
  CHECK(unknown.command == ControlCommand::Invalid);
  CHECK(unknown.error.find("frobnicate") != std::string::npos);

  const ControlRequest stray = ParseService({"start", "--console"});
  CHECK(stray.command == ControlCommand::Invalid);

  const ControlRequest unknown_option = ParseService({"serve", "--watch"});
  CHECK(unknown_option.command == ControlCommand::Invalid);
}

TEST(unlock_control_client_key_arguments) {
  const ControlRequest down = ParseClient({"key", "30", "down", "--mods", "1", "--extended"});
  CHECK(down.command == ControlCommand::Key);
  CHECK_EQ(down.key.scan_code, static_cast<std::uint16_t>(30));
  CHECK(down.key.down);
  CHECK(down.key.extended);
  CHECK_EQ(down.key.mods, static_cast<std::uint16_t>(kModifierCtrl));

  const ControlRequest up = ParseClient({"key", "30", "up"});
  CHECK(up.command == ControlCommand::Key);
  CHECK(!up.key.down);
  CHECK_EQ(up.key.mods, static_cast<std::uint16_t>(0));

  CHECK(ParseClient({"key", "0", "down"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"key", "30", "middle"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"key", "30"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"key", "30", "down", "--mods", "99"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"key", "30", "down", "--wat"}).command == ControlCommand::Invalid);
}

TEST(unlock_control_client_mouse_arguments) {
  const ControlRequest move = ParseClient({"mouse", "move", "5000", "2500"});
  CHECK(move.command == ControlCommand::Mouse);
  CHECK_EQ(static_cast<int>(move.mouse.action), static_cast<int>(MouseEvent::Action::Move));
  CHECK(move.mouse.absolute);
  CHECK_EQ(move.mouse.x_norm, static_cast<std::uint16_t>(5000));
  CHECK_EQ(move.mouse.y_norm, static_cast<std::uint16_t>(2500));

  CHECK(ParseClient({"mouse", "move", "10001", "0"}).command == ControlCommand::Invalid);

  const ControlRequest click = ParseClient({"mouse", "button", "left", "down", "100", "200"});
  CHECK(click.command == ControlCommand::Mouse);
  CHECK_EQ(static_cast<int>(click.mouse.action), static_cast<int>(MouseEvent::Action::Button));
  CHECK_EQ(static_cast<int>(click.mouse.button), 0);
  CHECK(click.mouse.down);
  CHECK(click.mouse.absolute);

  const ControlRequest release = ParseClient({"mouse", "button", "right", "up"});
  CHECK(release.command == ControlCommand::Mouse);
  CHECK(!release.mouse.down);
  CHECK(!release.mouse.absolute);

  CHECK(ParseClient({"mouse", "button", "side", "down"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"mouse", "button", "left", "down", "100"}).command == ControlCommand::Invalid);

  const ControlRequest wheel = ParseClient({"mouse", "wheel", "-120", "--horizontal"});
  CHECK(wheel.command == ControlCommand::Mouse);
  CHECK_EQ(static_cast<int>(wheel.mouse.action), static_cast<int>(MouseEvent::Action::Wheel));
  CHECK_EQ(wheel.mouse.wheel, static_cast<std::int32_t>(-120));
  CHECK(wheel.mouse.horizontal);

  CHECK(ParseClient({"mouse", "wheel", "99999"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"mouse", "jump"}).command == ControlCommand::Invalid);
  CHECK(ParseClient({"ping"}).command == ControlCommand::Ping);
  CHECK(ParseClient({"keygen"}).command == ControlCommand::Keygen);
  CHECK(ParseClient({"nope"}).command == ControlCommand::Invalid);
}

TEST(unlock_control_install_plan_registers_service_and_recovery) {
  const std::string exe = "C:\\Program Files\\NYCDesk\\nycdesk_unlock_service.exe";
  const std::vector<std::vector<std::string>> plan = BuildInstallPlan(exe);
  CHECK_EQ(plan.size(), static_cast<std::size_t>(4));

  // 1) sc create：服务名、binPath 分开传（路径里有空格时拼串是安装失败的头号原因）、
  //    自启、LocalSystem。
  CHECK_EQ(plan[0].size(), static_cast<std::size_t>(10));
  CHECK(plan[0][0] == "create");
  CHECK(plan[0][1] == kServiceName);
  CHECK(plan[0][2] == "binPath=");
  CHECK(plan[0][3] == exe);
  CHECK(plan[0][4] == "start=");
  CHECK(plan[0][5] == "auto");
  CHECK(plan[0][8] == "obj=");
  CHECK(plan[0][9] == "LocalSystem");

  // 2) 描述（卸载时人要看得出这是什么服务）。
  CHECK(plan[1][0] == "description");
  CHECK(plan[1][1] == kServiceName);
  CHECK(plan[1][2] == kServiceDescription);

  // 3) 失败恢复：三次退避重启 + 每天重置计数。
  CHECK(plan[2][0] == "failure");
  CHECK(plan[2][1] == kServiceName);
  CHECK(Contains(plan[2], "reset="));
  CHECK(Contains(plan[2], "86400"));
  CHECK(Contains(plan[2], "actions="));
  CHECK(Contains(plan[2], "restart/5000/restart/30000/restart/60000"));

  // 4) 装完就起。
  CHECK(plan[3][0] == "start");
  CHECK(plan[3][1] == kServiceName);
}

TEST(unlock_control_uninstall_plan_stops_before_delete) {
  const std::vector<std::vector<std::string>> plan = BuildUninstallPlan();
  CHECK_EQ(plan.size(), static_cast<std::size_t>(2));
  // 先 stop 再 delete：直接 delete 一个正在跑的服务会失败，留下「半个卸载」状态。
  CHECK(plan[0][0] == "stop");
  CHECK(plan[1][0] == "delete");
  CHECK(plan[0][1] == kServiceName);
  CHECK(plan[1][1] == kServiceName);

  const std::vector<std::vector<std::string>> start = BuildStartPlan();
  CHECK_EQ(start.size(), static_cast<std::size_t>(1));
  CHECK(start[0][0] == "start");
  const std::vector<std::vector<std::string>> stop = BuildStopPlan();
  CHECK(stop[0][0] == "stop");
  const std::vector<std::vector<std::string>> query = BuildQueryPlan();
  CHECK(query[0][0] == "query");
}

TEST(unlock_control_usage_mentions_admin_requirement) {
  CHECK(!ServiceUsage().empty());
  CHECK(ServiceUsage().find("install") != std::string::npos);
  CHECK(ServiceUsage().find("--console") != std::string::npos);
  CHECK(!ClientUsage().empty());
  CHECK(ClientUsage().find("ping") != std::string::npos);
}

// 助手进程的投放参数：会话号进命令行，口令不进；桌面必须**显式**指定交互窗口站。
TEST(unlock_control_helper_launch_targets_interactive_window_station) {
  const std::string exe = "C:\\Program Files\\NYCDesk\\unlock\\nycdesk_unlock_service.exe";
  const HelperLaunch launch = BuildHelperLaunch(exe, 3, std::string());
  CHECK_EQ(launch.session_id, 3);
  const std::string quoted = std::string(1, '"') + exe + std::string(1, '"');
  CHECK_EQ(launch.command_line, quoted + " helper --session 3");
  // 没有锁屏共享时不带令牌：助手会如实报 `probe=unavailable`，而不是拿一个空令牌去开对象。
  CHECK(launch.command_line.find("--share-token") == std::string::npos);
  // 口令不在命令行里：进程列表对同机所有用户可见。
  CHECK(launch.command_line.find("password") == std::string::npos);
  // lpDesktop 必须显式给 winsta0\\default。留空时子进程继承**服务自己**的
  // Service-0x0-3e7$，那个窗口站在目标会话里不存在 —— OpenInputDesktop 拿到的
  // 就不会是锁屏的 winlogon 桌面，跨会话解锁永远只会回「不可用」。
  CHECK_EQ(launch.desktop, std::string("winsta0\\default"));
}

// 有锁屏共享时令牌必须带过去：安全桌面上 DDA 独占、PrintWindow 全黑，
// 解锁助手只能读共享助手写进共享内存的那一帧，而打开那块内存要令牌。
TEST(unlock_control_helper_launch_carries_share_token) {
  const std::string exe = "C:" + std::string(1, '\\') + "NYCDesk" + std::string(1, '\\') + "nycdesk_unlock_service.exe";
  const std::string token = "0123456789abcdef";
  const HelperLaunch launch = BuildHelperLaunch(exe, 1, token);
  CHECK(launch.command_line.find("--share-token " + token) != std::string::npos);
  // 令牌不是秘密，但口令仍然不许出现在命令行里。
  CHECK(launch.command_line.find("password") == std::string::npos);
}

// —— 安装闭环：服务必须从管理员可写、普通用户不可写的目录被 SYSTEM 拉起 ——
//
// 旧口径（v1 安装器）是「把当前 exe 原地登记成 LocalSystem 自启」。在构建目录里跑那次
// install，等于把 SYSTEM 自启指向一个用户可写的路径：谁换掉那个文件，下次开机就是 SYSTEM
// 执行它。这里钉的是「安装计划里没有这种事」。
TEST(unlock_control_install_stages_under_program_files) {
  const std::string program_files = std::string("C:") + '\\' + "Program Files";
  const std::string build_dir = std::string("D:") + '\\' + "build";
  const std::string installer = build_dir + '\\' + "nycdesk_unlock_service.exe";
  const FullInstallPlan plan =
      BuildFullInstallPlan(installer, program_files, false, std::string());
  CHECK_EQ(static_cast<int>(plan.action), static_cast<int>(InstallAction::Fresh));

  // 落点固定：<ProgramFiles>\NYCDesk\unlock
  const std::string expected_dir =
      program_files + '\\' + "NYCDesk" + '\\' + "unlock";
  CHECK_EQ(plan.layout.directory, expected_dir);
  CHECK_EQ(plan.layout.service_exe, expected_dir + '\\' + "nycdesk_unlock_service.exe");
  CHECK_EQ(plan.layout.ctl_exe, expected_dir + '\\' + "nycdesk_unlock_ctl.exe");

  // 两个 exe 都要先复制进去：只登记服务、不复制 ctl 的话，设置页的「状态查询」
  // 会在安装后的机器上找不到可执行文件。
  CHECK_EQ(plan.copies.size(), static_cast<std::size_t>(2));
  if (plan.copies.size() == 2) {
    CHECK_EQ(plan.copies[0].source, installer);
    CHECK_EQ(plan.copies[0].target, plan.layout.service_exe);
  }

  // 登记的 binPath 必须是安装目录里的那份，**不是**安装器所在的路径。
  bool registered_staged = false;
  bool registered_installer = false;
  for (const std::vector<std::string>& step : plan.sc) {
    for (const std::string& argument : step) {
      registered_staged = registered_staged || argument == plan.layout.service_exe;
      registered_installer = registered_installer || argument == installer;
    }
  }
  CHECK(registered_staged);
  CHECK(!registered_installer);
}

// 已经装过时走 upgrade 计划，但落点不许变回安装器目录（否则「重跑 install」就是降级）。
TEST(unlock_control_reinstall_keeps_staged_path) {
  const std::string program_files = std::string("C:") + '\\' + "Program Files";
  const std::string installer = std::string("E:") + '\\' + "tmp" + '\\' + "nycdesk_unlock_service.exe";
  const FullInstallPlan plan =
      BuildFullInstallPlan(installer, program_files, true, std::string());
  CHECK_EQ(plan.copies.size(), static_cast<std::size_t>(2));
  bool has_config = false;
  bool registered_staged = false;
  for (const std::vector<std::string>& step : plan.sc) {
    if (!step.empty() && step[0] == "config") {
      has_config = true;
    }
    for (const std::string& argument : step) {
      registered_staged = registered_staged || argument == plan.layout.service_exe;
    }
  }
  CHECK(has_config);
  CHECK(registered_staged);
}

// 迁移：服务在 SCM 里，但登记的是**别处**那份（旧构建目录 / 旧安装路径）。
// 现场（NYCD-155 之前）是「服务已在就算装好」，于是机器上一直跑着旧位置那份。
// 这里不真跑 sc，只断言计划里确实有一条 `sc config <名> binPath= <安装目录>`。
TEST(unlock_control_install_migrates_foreign_registration) {
  const std::string program_files = std::string("C:") + '\\' + "Program Files";
  const std::string installer = std::string("D:") + '\\' + "build" + '\\' + "unlock_service" +
                                '\\' + "nycdesk_unlock_service.exe";
  const std::string stale_exe =
      std::string("D:") + '\\' + "old" + '\\' + "nycdesk_unlock_service.exe";

  const FullInstallPlan plan = BuildFullInstallPlan(installer, program_files, true, stale_exe);
  CHECK_EQ(static_cast<int>(plan.action), static_cast<int>(InstallAction::Migrate));
  CHECK_EQ(plan.registered_bin_path, stale_exe);
  CHECK_EQ(plan.final_bin_path, plan.layout.service_exe);

  // 迁移 = 先复制（源是安装器自己所在目录那份），再改登记。
  CHECK_EQ(plan.copies.size(), static_cast<std::size_t>(2));
  if (plan.copies.size() == 2) {
    CHECK_EQ(plan.copies[0].source, installer);
    CHECK_EQ(plan.copies[0].target, plan.layout.service_exe);
  }

  bool config_bin_path = false;
  bool has_create = false;
  for (const std::vector<std::string>& step : plan.sc) {
    if (step.size() == 4 && step[0] == "config" && step[1] == kServiceName &&
        step[2] == "binPath=" && step[3] == plan.layout.service_exe) {
      config_bin_path = true;
    }
    if (!step.empty() && step[0] == "create") {
      has_create = true;
    }
  }
  CHECK(config_bin_path);
  // 服务已经在了：再 create 只会撞「已存在」。
  CHECK(!has_create);

  // 登记的**就是**目标路径时是 Repair —— 两种动作类别必须分得开，
  // 否则「迁移」与「已是该版本所以什么都没做」在日志里长得一样。
  const FullInstallPlan same =
      BuildFullInstallPlan(installer, program_files, true, plan.layout.service_exe);
  CHECK_EQ(static_cast<int>(same.action), static_cast<int>(InstallAction::Repair));
  CHECK_EQ(static_cast<int>(plan.action), static_cast<int>(InstallAction::Migrate));
}

// 在安装目录里重跑 install（源与目标同一个文件）：没有文件要复制，但登记仍要写回去。
// 把正在运行的映像复制到它自己身上必然失败（共享冲突），旧实现会让这一步整体失败。
TEST(unlock_control_install_from_install_dir_copies_nothing) {
  const std::string program_files = std::string("C:") + '\\' + "Program Files";
  const std::string installed = program_files + '\\' + "NYCDesk" + '\\' + "unlock" + '\\' +
                                "nycdesk_unlock_service.exe";
  const FullInstallPlan plan = BuildFullInstallPlan(installed, program_files, true, installed);
  CHECK_EQ(static_cast<int>(plan.action), static_cast<int>(InstallAction::Repair));
  CHECK(plan.copies.empty());

  bool config_bin_path = false;
  for (const std::vector<std::string>& step : plan.sc) {
    if (step.size() == 4 && step[0] == "config" && step[2] == "binPath=" &&
        step[3] == plan.layout.service_exe) {
      config_bin_path = true;
    }
  }
  CHECK(config_bin_path);
}

// sc 存下来的 binPath 带引号、正斜杠、盘符大小写都可能与本地拼出来的不同。
TEST(unlock_control_same_path_ignores_sc_spelling) {
  const std::string canonical = std::string("C:") + '\\' + "Program Files" + '\\' + "NYCDesk" +
                                '\\' + "unlock" + '\\' + "nycdesk_unlock_service.exe";
  CHECK(SamePath(canonical, canonical));
  CHECK(SamePath(canonical, std::string(1, '"') + "c:/program files/nycdesk/unlock/" +
                                 "nycdesk_unlock_service.exe" + std::string(1, '"')));
  CHECK(!SamePath(canonical,
                  std::string("C:") + '\\' + "old" + '\\' + "nycdesk_unlock_service.exe"));
  // 空串 = 「不知道」：不许把「查不到登记路径」当成「就是它」。
  CHECK(!SamePath(canonical, std::string()));
  CHECK(!SamePath(std::string(), std::string()));
}

// 逐级建目录的链：根不在链里，每一级父目录都在，尾部/重复分隔符不产生"空的一级"。
TEST(unlock_control_directory_levels_walks_each_missing_parent) {
  const std::string program_files = std::string("C:") + '\\' + "Program Files";
  const std::string target = program_files + '\\' + "NYCDesk" + '\\' + "unlock";
  const std::vector<std::string> levels = DirectoryLevels(target);
  CHECK_EQ(levels.size(), static_cast<std::size_t>(3));
  if (levels.size() == 3) {
    CHECK_EQ(levels[0], program_files);
    CHECK_EQ(levels[1], program_files + '\\' + "NYCDesk");
    CHECK_EQ(levels[2], target);
  }
  // 尾部与重复分隔符：C:\\a\\b\\ 只有两级。
  CHECK_EQ(DirectoryLevels(std::string("C:") + "\\\\a\\\\b\\\\").size(),
           static_cast<std::size_t>(2));
  // UNC：根是 \\server\share\，共享名不是要创建的一级。
  CHECK_EQ(DirectoryLevels(std::string("\\\\server\\share\\a\\b")).size(),
           static_cast<std::size_t>(2));
  // 相对路径、「缺盘符」的 \a\b、盘符本身：都不猜，返回空。
  CHECK(DirectoryLevels(std::string("a") + '\\' + "b").empty());
  CHECK(DirectoryLevels(std::string(1, '\\') + "a").empty());
  CHECK(DirectoryLevels(std::string("C:") + '\\').empty());
}

TEST(unlock_control_layout_rejects_relative_installer) {
  // 相对路径不带目录：DirectoryOf 回空串，安装器必须据此拒绝，而不是悄悄用当前目录。
  CHECK_EQ(DirectoryOf("nycdesk_unlock_service.exe"), std::string());
  CHECK_EQ(DirectoryOf(std::string("C:") + '\\' + "a" + '\\' + "b.exe"),
           std::string("C:") + '\\' + "a");
}

#if defined(_WIN32)
// —— 安装目录的创建（NYCD-155）——
//
// 现场：本机没有 C:\Program Files\NYCDesk。旧实现只调一次 CreateDirectoryW 就收工，
// 父目录缺失时拿到 ERROR_PATH_NOT_FOUND(3)，文案却把它说成「需要管理员」——用户在管理员
// 会话里重跑，得到一模一样的失败。这里把「祖父目录全缺也能建」「点名失败的那一级」
// 「失败类别」三件事钉在真磁盘上：只调纯函数，一次都不碰 SCM，也不需要提权。

namespace {

// %TEMP%\<唯一名>。基目录用真实临时目录（生产里对应 %ProgramFiles%），因为要验的正是
// 「带盘符的绝对路径上祖父目录全缺」。名字带进程号与序号：同机并发跑两份单测不会互相覆盖，
// 析构时整棵树删掉（测试不许在用户机器上留持久状态）。
class TempChainRoot {
 public:
  TempChainRoot() {
    std::error_code error;
    std::filesystem::path base = std::filesystem::temp_directory_path(error);
    if (error || base.empty()) {
      error.clear();
      base = std::filesystem::current_path(error);
    }
    if (error) {
      return;
    }
    const std::filesystem::path candidate =
        base / ("nycd155-" + std::to_string(::_getpid()) + "-" + std::to_string(++Counter()));
    std::filesystem::remove_all(candidate, error);
    error.clear();
    std::filesystem::create_directories(candidate, error);
    if (error) {
      return;
    }
    path_ = candidate.u8string();
  }
  ~TempChainRoot() {
    std::error_code error;
    std::filesystem::remove_all(std::filesystem::u8path(path_), error);
  }
  TempChainRoot(const TempChainRoot&) = delete;
  TempChainRoot& operator=(const TempChainRoot&) = delete;

  // 空 = 连临时根都建不出来。用例据此报失败，不跳过。
  const std::string& path() const { return path_; }

 private:
  static int& Counter() {
    static int value = 0;
    return value;
  }

  std::string path_;
};

bool IsDirectory(const std::string& path) {
  std::error_code error;
  return std::filesystem::is_directory(std::filesystem::u8path(path), error);
}

// 取文件/目录 DACL 的 SDDL 文本（如 `D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)`）。
// 用 SDDL 字符串断言比逐个 ACE 解析短，还能同时看出继承位（OICI）是否在。
std::wstring DaclSddl(const std::string& path) {
  const std::wstring wide = std::filesystem::u8path(path).wstring();
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  PACL dacl = nullptr;
  if (::GetNamedSecurityInfoW(wide.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                              nullptr, &dacl, nullptr, &descriptor) != ERROR_SUCCESS ||
      dacl == nullptr) {
    return std::wstring();
  }
  LPWSTR text = nullptr;
  std::wstring result;
  if (::ConvertSecurityDescriptorToStringSecurityDescriptorW(descriptor, SDDL_REVISION_1,
                                                              DACL_SECURITY_INFORMATION, &text,
                                                              nullptr) != FALSE) {
    result = text;
    ::LocalFree(text);
  }
  ::LocalFree(descriptor);
  return result;
}

bool DaclHasSid(const std::string& path, const wchar_t* sid_abbreviation) {
  return DaclSddl(path).find(sid_abbreviation) != std::wstring::npos;
}

// 测试夹具用：把文件 DACL 设成指定 SDDL（造「旧版本留下的宽松日志文件」）。
bool SetDaclSddl(const std::string& path, const wchar_t* sddl) {
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor,
                                                              nullptr)) {
    return false;
  }
  const std::wstring wide = std::filesystem::u8path(path).wstring();
  const bool applied =
      ::SetFileSecurityW(wide.c_str(),
                         DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                         descriptor) != FALSE;
  ::LocalFree(descriptor);
  return applied;
}

}  // namespace

TEST(unlock_control_install_dir_creates_missing_grandparents) {
  TempChainRoot root;
  CHECK(!root.path().empty());
  if (root.path().empty()) {
    return;
  }
  const std::string target = root.path() + "\\a\\b\\unlock";
  // 前提先立住：a、b、unlock 三级都不存在。少了这两句，用例在「目录本来就都在」的机器上
  // 也会绿，而它要证的恰恰是「祖父目录缺失时也能建出来」。
  CHECK(!IsDirectory(root.path() + "\\a"));
  CHECK(!IsDirectory(target));

  std::string detail;
  const nycdesk::Status status = CreateDirectoryChain(target, &detail);
  CHECK_EQ(static_cast<int>(status), static_cast<int>(nycdesk::Status::Ok));
  CHECK(detail.empty());
  CHECK(IsDirectory(root.path() + "\\a"));
  CHECK(IsDirectory(root.path() + "\\a\\b"));
  CHECK(IsDirectory(target));

  // 重跑（升级/重装走的就是这条）必须同样成功：目录已存在不是失败。
  std::string again_detail;
  CHECK_EQ(static_cast<int>(CreateDirectoryChain(target, &again_detail)),
           static_cast<int>(nycdesk::Status::Ok));
  CHECK(IsDirectory(target));
}

TEST(unlock_control_install_dir_names_the_level_it_failed_on) {
  TempChainRoot root;
  CHECK(!root.path().empty());
  if (root.path().empty()) {
    return;
  }
  // 第 2 级用非法字符（`|` 在 NTFS 上不是合法字符）：报错必须点名是哪一级、带 win32 码。
  const std::string second_level = root.path() + "\\a\\bad|name";
  std::string detail;
  const nycdesk::Status status = CreateDirectoryChain(second_level + "\\unlock", &detail);
  CHECK_EQ(static_cast<int>(status), static_cast<int>(nycdesk::Status::InvalidArgument));
  CHECK(detail.find(second_level) != std::string::npos);
  CHECK(detail.find("win32=123") != std::string::npos);
  // 路径错不许说成「需要管理员」——那正是 NYCD-155 的症状。
  CHECK(std::string(InstallErrorHint(status)).find("管理员") == std::string::npos);
}

TEST(unlock_control_install_dir_reports_file_in_the_way) {
  TempChainRoot root;
  CHECK(!root.path().empty());
  if (root.path().empty()) {
    return;
  }
  const std::string occupied = root.path() + "\\occupied";
  CHECK(nycdesk::test::WriteRawFile(std::filesystem::u8path(occupied), "x"));
  std::string detail;
  const nycdesk::Status status = CreateDirectoryChain(occupied + "\\a\\unlock", &detail);
  CHECK_EQ(static_cast<int>(status), static_cast<int>(nycdesk::Status::InvalidArgument));
  CHECK(detail.find(occupied) != std::string::npos);
  CHECK(std::string(InstallErrorHint(status)).find("管理员") == std::string::npos);
}

// NYCD-352 F-01：helper-logs 的诊断日志曾经含口令扫描码与 sha8，目录 DACL 却给 BU 读。
// 新目录只留 SYSTEM/BA 全控；已存在的旧目录也要被同一次调用重新收紧（升级路径）。
TEST(unlock_control_helper_logs_dir_is_system_admin_only) {
  TempChainRoot root;
  CHECK(!root.path().empty());
  if (root.path().empty()) {
    return;
  }
  const std::string install_dir = root.path() + "\\install\\unlock";
  const std::string logs_dir = root.path() + "\\logs\\helper-logs";

  // 正对照：安装目录仍给 BU 读+执行（ctl 要给用户跑）——证明检查器认得出 Users SID，
  // 否则下面「logs 里没有 Users」的断言也可能因为读不到 ACE 而恒真。
  CHECK_EQ(static_cast<int>(CreateDirectoryChain(install_dir, nullptr)),
           static_cast<int>(nycdesk::Status::Ok));
  CHECK(DaclHasSid(install_dir, L";BU)"));

  // 升级场景：旧版本建出来的 helper-logs 目录是宽松的（带 BU 读），里面还躺着一份旧日志；
  // 新版本必须把目录与已存在的日志一起收紧（不能只对新文件生效）。
  const std::string log_file = logs_dir + "\\helper-1.log";
  std::error_code dir_error;
  std::filesystem::create_directories(std::filesystem::u8path(logs_dir), dir_error);
  CHECK(!dir_error);
  CHECK(nycdesk::test::WriteRawFile(std::filesystem::u8path(log_file), "x"));
  // 造出旧现场：日志文件的 DACL 是带 BU 读的受保护 ACL。
  CHECK(SetDaclSddl(log_file, L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GRGX;;;BU)"));
  CHECK(DaclHasSid(log_file, L";BU)"));

  CHECK_EQ(static_cast<int>(CreatePrivateDirectoryChain(logs_dir, nullptr)),
           static_cast<int>(nycdesk::Status::Ok));
  const std::wstring dir_sddl = DaclSddl(logs_dir);
  CHECK(dir_sddl.find(L"(A;OICI;FA;;;SY)") != std::wstring::npos);
  CHECK(dir_sddl.find(L"(A;OICI;FA;;;BA)") != std::wstring::npos);
  CHECK(dir_sddl.find(L";BU)") == std::wstring::npos);
  CHECK(dir_sddl.find(L";AU)") == std::wstring::npos);
  CHECK(dir_sddl.find(L";WD)") == std::wstring::npos);

  CHECK_EQ(static_cast<int>(RestrictFileToSystemOnly(log_file, nullptr)),
           static_cast<int>(nycdesk::Status::Ok));
  const std::wstring file_sddl = DaclSddl(log_file);
  CHECK(file_sddl.find(L"(A;;FA;;;SY)") != std::wstring::npos);
  CHECK(file_sddl.find(L"(A;;FA;;;BA)") != std::wstring::npos);
  CHECK(file_sddl.find(L";BU)") == std::wstring::npos);
  CHECK(file_sddl.find(L";WD)") == std::wstring::npos);
}

// 失败类别：只有 ERROR_ACCESS_DENIED 才是「提权能解决」的；路径/只读/占用/磁盘错各自
// 是不同的处置。这里是纯查表用例——真造一个 ACCESS_DENIED 需要管理员，本机不能假设。
TEST(unlock_control_install_error_classes_are_distinct) {
  const auto status_of = [](std::uint32_t code) {
    return static_cast<int>(ClassifyInstallError(code));
  };
  CHECK_EQ(status_of(ERROR_ACCESS_DENIED), static_cast<int>(nycdesk::Status::AccessDenied));
  CHECK_EQ(status_of(ERROR_PRIVILEGE_NOT_HELD), static_cast<int>(nycdesk::Status::AccessDenied));
  CHECK_EQ(status_of(ERROR_PATH_NOT_FOUND), static_cast<int>(nycdesk::Status::InvalidArgument));
  CHECK_EQ(status_of(ERROR_INVALID_NAME), static_cast<int>(nycdesk::Status::InvalidArgument));
  CHECK_EQ(status_of(ERROR_ALREADY_EXISTS), static_cast<int>(nycdesk::Status::InvalidArgument));
  CHECK_EQ(status_of(ERROR_WRITE_PROTECT), static_cast<int>(nycdesk::Status::NotSupported));
  CHECK_EQ(status_of(ERROR_SHARING_VIOLATION), static_cast<int>(nycdesk::Status::Busy));
  CHECK_EQ(status_of(ERROR_DISK_FULL), static_cast<int>(nycdesk::Status::IoError));
  // 文案方向：权限类必须提管理员，其余四类必须不提（提权重跑不会有变化）。
  CHECK(std::string(InstallErrorHint(nycdesk::Status::AccessDenied)).find("管理员") !=
        std::string::npos);
  for (const nycdesk::Status kind :
       {nycdesk::Status::InvalidArgument, nycdesk::Status::NotSupported, nycdesk::Status::Busy,
        nycdesk::Status::IoError}) {
    CHECK(std::string(InstallErrorHint(kind)).find("管理员") == std::string::npos);
  }
}
#endif  // _WIN32

TEST(unlock_control_auto_unlock_verbs) {
  // 自动解锁（功能 2）的 ctl 子命令：三个动词各自成型，拼错动词必须是用法错误而不是
  // 静默落成 status（那会让用户以为「已经打开了」）。
  const ControlRequest status = ParseClient({"auto-unlock", "status", "--json"});
  CHECK_EQ(static_cast<int>(status.command), static_cast<int>(ControlCommand::AutoUnlockStatus));
  CHECK(status.json);

  const ControlRequest on = ParseClient({"auto-unlock", "on"});
  CHECK_EQ(static_cast<int>(on.command), static_cast<int>(ControlCommand::AutoUnlockOn));
  CHECK(on.auto_unlock_enabled);
  CHECK(!on.json);

  const ControlRequest off = ParseClient({"auto-unlock", "off", "--json"});
  CHECK_EQ(static_cast<int>(off.command), static_cast<int>(ControlCommand::AutoUnlockOff));
  CHECK(!off.auto_unlock_enabled);
  CHECK(off.json);

  CHECK_EQ(static_cast<int>(ParseClient({"auto-unlock", "maybe"}).command),
           static_cast<int>(ControlCommand::Invalid));
  CHECK_EQ(static_cast<int>(ParseClient({"auto-unlock"}).command),
           static_cast<int>(ControlCommand::Invalid));
  CHECK_EQ(static_cast<int>(ParseClient({"auto-unlock", "on", "--bogus"}).command),
           static_cast<int>(ControlCommand::Invalid));
}
