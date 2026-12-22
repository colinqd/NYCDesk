// 控制命令解析与安装计划（纯逻辑）。

#include "nycdesk/unlock/control.hpp"

#include <cstdlib>
#include <string>

namespace nycdesk {
namespace unlock {
namespace {

bool ParseInt(const std::string& text, long* out) {
  if (text.empty()) {
    return false;
  }
  char* end = nullptr;
  const long value = std::strtol(text.c_str(), &end, 10);
  if (end == nullptr || *end != '\0') {
    return false;
  }
  *out = value;
  return true;
}

bool ParseSession(const std::string& text, int* out) {
  long value = 0;
  if (!ParseInt(text, &value) || value < 0 || value > 65535) {
    return false;
  }
  *out = static_cast<int>(value);
  return true;
}

bool ParseU16InRange(const std::string& text, std::uint16_t max_value, std::uint16_t* out) {
  long value = 0;
  if (!ParseInt(text, &value) || value < 0 || value > max_value) {
    return false;
  }
  *out = static_cast<std::uint16_t>(value);
  return true;
}

bool ParseButton(const std::string& text, std::uint8_t* out) {
  if (text == "left") {
    *out = 0;
  } else if (text == "right") {
    *out = 1;
  } else if (text == "middle") {
    *out = 2;
  } else if (text == "x1") {
    *out = 3;
  } else if (text == "x2") {
    *out = 4;
  } else {
    return false;
  }
  return true;
}

ControlRequest Invalid(std::string reason) {
  ControlRequest request;
  request.command = ControlCommand::Invalid;
  request.error = std::move(reason);
  return request;
}

// 客户端（ctl）命令集。
ControlRequest ParseClientArgs(const std::vector<std::string>& args) {
  ControlRequest request;
  if (args.empty()) {
    request.command = ControlCommand::Help;
    return request;
  }
  if (args[0] == "ping") {
    request.command = ControlCommand::Ping;
    return request;
  }
  if (args[0] == "keygen") {
    request.command = ControlCommand::Keygen;
    return request;
  }
  if (args[0] == "status") {
    // status [--json]
    request.command = ControlCommand::Status;
    for (std::size_t index = 1; index < args.size(); ++index) {
      if (args[index] == "--json") {
        request.json = true;
      } else {
        return Invalid("status 的未知参数：" + args[index]);
      }
    }
    return request;
  }
  if (args[0] == "service") {
    // service <on|off>：真的启停 SCM 服务（这就是客户端设置里的那个开关）。
    if (args.size() < 2) {
      return Invalid("service 需要 <on|off>");
    }
    if (args[1] != "on" && args[1] != "off") {
      return Invalid("service 的取值只能是 on 或 off");
    }
    request.command = ControlCommand::ServicePower;
    request.service_enabled = args[1] == "on";
    for (std::size_t index = 2; index < args.size(); ++index) {
      if (args[index] == "--json") {
        request.json = true;
      } else {
        return Invalid("service 的未知参数：" + args[index]);
      }
    }
    return request;
  }
  if (args[0] == "auto-unlock") {
    // auto-unlock <status|on|off|forget> [--json]
    if (args.size() < 2) {
      return Invalid("auto-unlock 需要 <status|on|off|forget>");
    }
    if (args[1] == "status") {
      request.command = ControlCommand::AutoUnlockStatus;
    } else if (args[1] == "on") {
      request.command = ControlCommand::AutoUnlockOn;
      request.auto_unlock_enabled = true;
    } else if (args[1] == "off") {
      request.command = ControlCommand::AutoUnlockOff;
      request.auto_unlock_enabled = false;
    } else if (args[1] == "forget") {
      request.command = ControlCommand::AutoUnlockForget;
    } else {
      return Invalid("auto-unlock 的取值只能是 status / on / off / forget");
    }
    for (std::size_t index = 2; index < args.size(); ++index) {
      if (args[index] == "--json") {
        request.json = true;
      } else {
        return Invalid("auto-unlock 的未知参数：" + args[index]);
      }
    }
    return request;
  }
  if (args[0] == "key") {
    // key <scan> <down|up> [--mods N] [--extended]
    if (args.size() < 3) {
      return Invalid("key 需要 <scan_code> <down|up>");
    }
    std::uint16_t scan = 0;
    if (!ParseU16InRange(args[1], 0xFFFF, &scan) || scan == 0) {
      return Invalid("scan_code 必须是 1..65535 的十进制整数");
    }
    if (args[2] != "down" && args[2] != "up") {
      return Invalid("第二个参数必须是 down 或 up");
    }
    request.key.scan_code = scan;
    request.key.down = args[2] == "down";
    for (std::size_t index = 3; index < args.size(); ++index) {
      if (args[index] == "--extended") {
        request.key.extended = true;
      } else if (args[index] == "--mods" && index + 1 < args.size()) {
        std::uint16_t mods = 0;
        if (!ParseU16InRange(args[index + 1], kModifierKnownMask, &mods)) {
          return Invalid("--mods 必须是 0..15 的整数（bit0 Ctrl / bit1 Alt / bit2 Shift / bit3 Meta）");
        }
        request.key.mods = mods;
        ++index;
      } else {
        return Invalid("key 的未知参数：" + args[index]);
      }
    }
    request.command = ControlCommand::Key;
    return request;
  }
  if (args[0] == "mouse") {
    if (args.size() < 2) {
      return Invalid("mouse 需要 move|button|wheel");
    }
    if (args[1] == "move") {
      if (args.size() != 4) {
        return Invalid("mouse move 需要 <x_norm> <y_norm>");
      }
      std::uint16_t x = 0;
      std::uint16_t y = 0;
      if (!ParseU16InRange(args[2], 10000, &x) || !ParseU16InRange(args[3], 10000, &y)) {
        return Invalid("坐标必须归一化到 0..10000");
      }
      request.mouse.action = MouseEvent::Action::Move;
      request.mouse.absolute = true;
      request.mouse.x_norm = x;
      request.mouse.y_norm = y;
      request.command = ControlCommand::Mouse;
      return request;
    }
    if (args[1] == "button") {
      if (args.size() != 4 && args.size() != 6) {
        return Invalid("mouse button 需要 <left|right|middle|x1|x2> <down|up> [x_norm y_norm]");
      }
      std::uint8_t button = 0;
      if (!ParseButton(args[2], &button)) {
        return Invalid("按键名必须是 left/right/middle/x1/x2：" + args[2]);
      }
      if (args[3] != "down" && args[3] != "up") {
        return Invalid("第四个参数必须是 down 或 up");
      }
      request.mouse.action = MouseEvent::Action::Button;
      request.mouse.button = button;
      request.mouse.down = args[3] == "down";
      if (args.size() == 6) {
        std::uint16_t x = 0;
        std::uint16_t y = 0;
        if (!ParseU16InRange(args[4], 10000, &x) || !ParseU16InRange(args[5], 10000, &y)) {
          return Invalid("坐标必须归一化到 0..10000");
        }
        request.mouse.absolute = true;
        request.mouse.x_norm = x;
        request.mouse.y_norm = y;
      }
      request.command = ControlCommand::Mouse;
      return request;
    }
    if (args[1] == "wheel") {
      if (args.size() < 3) {
        return Invalid("mouse wheel 需要 <delta>");
      }
      long delta = 0;
      if (!ParseInt(args[2], &delta) || delta < -12000 || delta > 12000) {
        return Invalid("wheel 的 delta 必须是 -12000..12000 的整数");
      }
      request.mouse.action = MouseEvent::Action::Wheel;
      request.mouse.wheel = static_cast<std::int32_t>(delta);
      std::size_t index = 3;
      while (index < args.size()) {
        if (args[index] == "--horizontal") {
          request.mouse.horizontal = true;
          ++index;
        } else if (index + 1 < args.size()) {
          std::uint16_t x = 0;
          std::uint16_t y = 0;
          if (!ParseU16InRange(args[index], 10000, &x) ||
              !ParseU16InRange(args[index + 1], 10000, &y)) {
            return Invalid("坐标必须归一化到 0..10000");
          }
          request.mouse.absolute = true;
          request.mouse.x_norm = x;
          request.mouse.y_norm = y;
          index += 2;
        } else {
          return Invalid("mouse wheel 的未知参数：" + args[index]);
        }
      }
      request.command = ControlCommand::Mouse;
      return request;
    }
    return Invalid("mouse 只支持 move/button/wheel");
  }
  return Invalid("未知命令：" + args[0]);
}

// 服务端命令集。
ControlRequest ParseServiceArgs(const std::vector<std::string>& args) {
  ControlRequest request;
  if (args.empty()) {
    request.command = ControlCommand::Help;
    return request;
  }
  const std::string& command = args[0];
  if (command == "install") {
    request.command = ControlCommand::Install;
  } else if (command == "uninstall") {
    request.command = ControlCommand::Uninstall;
  } else if (command == "start") {
    request.command = ControlCommand::Start;
  } else if (command == "stop") {
    request.command = ControlCommand::Stop;
  } else if (command == "query") {
    request.command = ControlCommand::Query;
  } else if (command == "serve") {
    request.command = ControlCommand::Serve;
  } else if (command == "helper") {
    request.command = ControlCommand::Helper;
  } else if (command == "lock-screen-helper") {
    request.command = ControlCommand::LockScreenHelper;
  } else {
    return Invalid("未知命令：" + command);
  }
  for (std::size_t index = 1; index < args.size(); ++index) {
    const std::string& item = args[index];
    if (item == "--console" && request.command == ControlCommand::Serve) {
      request.console = true;
    } else if (item == "--exe" && request.command == ControlCommand::Install && index + 1 < args.size()) {
      request.exe_path = args[++index];
    } else if (item == "--diag" && request.command == ControlCommand::Helper) {
      request.unlock_probe = true;
    } else if (item == "--share-token" && request.command == ControlCommand::Helper &&
               index + 1 < args.size()) {
      // 解锁助手读共享帧用（见 `CurrentLockShareToken` 的理由）。令牌非法就不带，
      // 助手会如实报 `probe=unavailable` —— 比带着一个坏令牌去开对象好定位。
      const std::string token = args[++index];
      if (IsValidLockShareToken(token)) {
        request.lock_token = token;
      }
    } else if (item == "--session" && index + 1 < args.size()) {
      if (!ParseSession(args[index + 1], &request.session_id)) {
        return Invalid("--session 必须是 0..65535 的整数");
      }
      ++index;
    } else if (item == "--key" && index + 1 < args.size()) {
      request.key_path = args[++index];
    } else if (item == "--token" && request.command == ControlCommand::LockScreenHelper &&
               index + 1 < args.size()) {
      request.lock_token = args[++index];
      if (!IsValidLockShareToken(request.lock_token)) {
        return Invalid("--token 必须是 16 个小写十六进制字符");
      }
    } else if (item == "--rect" && request.command == ControlCommand::LockScreenHelper &&
               index + 1 < args.size()) {
      const std::string spec = args[++index];
      long x = 0;
      long y = 0;
      long w = 0;
      long h = 0;
      const std::size_t c1 = spec.find(',');
      const std::size_t c2 = c1 == std::string::npos ? std::string::npos : spec.find(',', c1 + 1);
      const std::size_t c3 = c2 == std::string::npos ? std::string::npos : spec.find(',', c2 + 1);
      if (c3 == std::string::npos ||
          !ParseInt(spec.substr(0, c1), &x) ||
          !ParseInt(spec.substr(c1 + 1, c2 - c1 - 1), &y) ||
          !ParseInt(spec.substr(c2 + 1, c3 - c2 - 1), &w) ||
          !ParseInt(spec.substr(c3 + 1), &h) || w < 0 || h < 0 || w > 16384 || h > 16384) {
        return Invalid("--rect 必须是 x,y,w,h（宽高 0..16384）");
      }
      request.lock_target.x = static_cast<std::int32_t>(x);
      request.lock_target.y = static_cast<std::int32_t>(y);
      request.lock_target.width = static_cast<std::uint32_t>(w);
      request.lock_target.height = static_cast<std::uint32_t>(h);
    } else if (item == "--fps" && request.command == ControlCommand::LockScreenHelper &&
               index + 1 < args.size()) {
      long fps = 0;
      if (!ParseInt(args[++index], &fps) || fps < 1 || fps > 60) {
        return Invalid("--fps 必须是 1..60");
      }
      request.lock_target.max_fps = static_cast<std::uint16_t>(fps);
    } else {
      return Invalid("未知参数：" + item);
    }
  }
  return request;
}

}  // namespace

ControlRequest ParseControlArgs(int argc, const char* const* argv, bool service) {
  std::vector<std::string> args;
  for (int index = 1; index < argc; ++index) {
    if (argv[index] != nullptr) {
      args.emplace_back(argv[index]);
    }
  }
  return service ? ParseServiceArgs(args) : ParseClientArgs(args);
}

namespace {

// 安装目录跟在传入的根目录同一种分隔符下：调用方（真实安装）给的是 %ProgramFiles%，
// 单测给的是字面量，两边都不该被强行改成另一种写法。
char SeparatorFor(const std::string& path) {
  const std::size_t back = path.find_last_of('\\');
  const std::size_t slash = path.find_last_of('/');
  if (back == std::string::npos && slash == std::string::npos) {
    return '\\';
  }
  return back == std::string::npos || (slash != std::string::npos && slash > back) ? '/' : '\\';
}

bool IsSeparator(char c) { return c == '\\' || c == '/'; }

// 绝对路径的根前缀长度（含目录分隔符）：`C:\`、`\\server\share\`。0 = 不是绝对路径。
// 只认这两种：`\a\b`（缺盘符，会被当前盘解释）与 `\\?\`（扩展前缀）都不在安装路径上出现，
// 认不出来就如实拒绝，而不是替调用方猜一个盘。
std::size_t AbsoluteRootLength(const std::string& path) {
  if (path.size() >= 2 && IsSeparator(path[0]) && IsSeparator(path[1])) {
    std::size_t index = 2;
    int parts = 0;
    while (parts < 2 && index < path.size()) {
      const std::size_t start = index;
      while (index < path.size() && !IsSeparator(path[index])) {
        ++index;
      }
      if (index == start) {
        return 0;
      }
      ++parts;
      if (index < path.size()) {
        ++index;
      }
    }
    return parts == 2 ? index : 0;
  }
  const bool drive = path.size() >= 3 &&
                     ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
                     path[1] == ':' && IsSeparator(path[2]);
  return drive ? 3 : 0;
}

char LowerAscii(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

}  // namespace

std::string DirectoryOf(const std::string& path) {
  const std::size_t cut = path.find_last_of("\\/");
  if (cut == std::string::npos) {
    return std::string();
  }
  return path.substr(0, cut);
}

InstallLayout BuildInstallLayout(const std::string& program_files_dir) {
  InstallLayout layout;
  const char separator = SeparatorFor(program_files_dir);
  std::string base = program_files_dir;
  while (!base.empty() && (base.back() == '\\' || base.back() == '/')) {
    base.pop_back();
  }
  layout.directory = base + separator + "NYCDesk" + separator + "unlock";
  layout.service_exe = layout.directory + separator + "nycdesk_unlock_service.exe";
  layout.ctl_exe = layout.directory + separator + "nycdesk_unlock_ctl.exe";
  return layout;
}

const char* InstallActionName(InstallAction action) noexcept {
  switch (action) {
    case InstallAction::Fresh:
      return "Fresh";
    case InstallAction::Migrate:
      return "Migrate";
    case InstallAction::Repair:
      return "Repair";
  }
  return "Unknown";
}

bool SamePath(const std::string& left, const std::string& right) {
  if (left.empty() || right.empty()) {
    return false;
  }
  // sc 把 binPath 原样存进注册表：带引号、正斜杠、盘符大小写都可能与本地拼出来的不同。
  std::string a = left;
  std::string b = right;
  for (std::string* text : {&a, &b}) {
    while (!text->empty() && (text->front() == ' ' || text->front() == '"')) {
      text->erase(text->begin());
    }
    while (!text->empty() && (text->back() == ' ' || text->back() == '"')) {
      text->pop_back();
    }
    for (char& c : *text) {
      c = IsSeparator(c) ? '\\' : LowerAscii(c);
    }
  }
  return a == b;
}

std::vector<std::string> DirectoryLevels(const std::string& directory) {
  std::vector<std::string> levels;
  const std::size_t root = AbsoluteRootLength(directory);
  if (root == 0) {
    return levels;
  }
  std::string current = directory.substr(0, root);
  if (current.empty() || !IsSeparator(current.back())) {
    current += '\\';
  }
  std::size_t index = root;
  while (index < directory.size()) {
    const std::size_t start = index;
    while (index < directory.size() && !IsSeparator(directory[index])) {
      ++index;
    }
    const std::string segment = directory.substr(start, index - start);
    while (index < directory.size() && IsSeparator(directory[index])) {
      ++index;
    }
    if (segment.empty()) {
      continue;
    }
    current += segment;
    levels.push_back(current);
    current += '\\';
  }
  return levels;
}

FullInstallPlan BuildFullInstallPlan(const std::string& installer_exe_path,
                                     const std::string& program_files_dir, bool already_installed,
                                     const std::string& registered_bin_path) {
  FullInstallPlan plan;
  plan.layout = BuildInstallLayout(program_files_dir);
  plan.registered_bin_path = already_installed ? registered_bin_path : std::string();
  plan.final_bin_path = plan.layout.service_exe;
  if (!already_installed) {
    plan.action = InstallAction::Fresh;
  } else if (!registered_bin_path.empty() && !SamePath(registered_bin_path, plan.final_bin_path)) {
    // 服务登记在别处（旧构建目录、旧安装路径、另一份拷贝）：这一次是**迁移**。
    // 当成「已是该版本」跳过，机器上就会一直跑着旧位置那份，而新装的文件永远不被 SCM 使用。
    plan.action = InstallAction::Migrate;
  } else {
    plan.action = InstallAction::Repair;
  }
  // 两个 exe 都从**安装器所在目录**复制到安装目录：服务与 ctl 必须同版本，
  // 只复制一个会让「状态查询」在装好之后找不到程序。
  // 源与目标同一个文件时（在安装目录里重跑 install）不复制：把正在运行的映像复制到自己
  // 身上必然失败（共享冲突），而这一趟本来就没有文件要更新。
  const std::string source_dir = DirectoryOf(installer_exe_path);
  if (!source_dir.empty()) {
    const InstallFiles service_copy{installer_exe_path, plan.layout.service_exe};
    const InstallFiles ctl_copy{source_dir + SeparatorFor(source_dir) + "nycdesk_unlock_ctl.exe",
                                plan.layout.ctl_exe};
    if (!SamePath(service_copy.source, service_copy.target)) {
      plan.copies.push_back(service_copy);
    }
    if (!SamePath(ctl_copy.source, ctl_copy.target)) {
      plan.copies.push_back(ctl_copy);
    }
  }
  // binPath 永远是安装目录里的那份：安装器自己被放在构建目录/下载目录/共享目录里，
  // 那些位置别人可写。
  plan.sc = already_installed ? BuildUpgradePlan(plan.layout.service_exe)
                              : BuildInstallPlan(plan.layout.service_exe);
  return plan;
}

HelperLaunch BuildHelperLaunch(const std::string& exe_path, int session_id,
                               const std::string& share_token) {
  HelperLaunch launch;
  launch.session_id = session_id;
  launch.command_line = "\"" + exe_path + "\" helper --session " + std::to_string(session_id);
  // 令牌不是秘密（对象名对同机进程可见，ACL 才是边界），但它是解锁助手读共享帧的唯一入口。
  // 空 = 此刻没有锁屏共享，助手自己采（会失败，如实报 `probe=unavailable`）。
  if (!share_token.empty()) {
    launch.command_line += " --share-token " + share_token;
  }
  // 目标会话的**交互窗口站**。CreateProcessAsUser 在 lpDesktop 为空时让子进程继承父进程
  // 的窗口站/桌面，而服务的父窗口站是会话 0 的 Service-0x0-3e7$ —— 那个窗口站在目标会话
  // 里根本不存在。于是子进程的 OpenInputDesktop 拿不到 winsta0，锁屏的 winlogon 桌面
  // 也就永远打不开（表现是「助手进程不可用」，而代码看起来一切正常）。
  launch.desktop = R"(winsta0\default)";
  return launch;
}

HelperLaunch BuildLockScreenHelperLaunch(const std::string& exe_path, int session_id,
                                         const std::string& token, const LockScreenStart& target) {
  HelperLaunch launch;
  launch.session_id = session_id;
  launch.command_line = "\"" + exe_path + "\" lock-screen-helper --session " +
                        std::to_string(session_id) + " --token " + token + " --rect " +
                        std::to_string(target.x) + "," + std::to_string(target.y) + "," +
                        std::to_string(target.width) + "," + std::to_string(target.height) +
                        " --fps " + std::to_string(target.max_fps);
  launch.desktop = R"(winsta0\default)";
  return launch;
}

std::vector<std::vector<std::string>> BuildInstallPlan(const std::string& exe_path) {
  // 恢复动作：立即重启（5s）→ 30s → 60s，之后每天重置计数。崩溃循环退避而不是无限
  // 1 秒一崩，是「服务装好了但机器被拖垮」与「服务停着没人知道」之间的折中。
  return {
      {"create", kServiceName, "binPath=", exe_path, "start=", "auto",
       "DisplayName=", kServiceDisplayName, "obj=", "LocalSystem"},
      {"description", kServiceName, kServiceDescription},
      {"failure", kServiceName, "reset=", "86400", "actions=",
       "restart/5000/restart/30000/restart/60000"},
      {"start", kServiceName},
  };
}

std::vector<std::vector<std::string>> BuildUpgradePlan(const std::string& exe_path) {
  return {
      {"config", kServiceName, "binPath=", exe_path},
      {"config", kServiceName, "start=", "auto"},
  };
}

std::vector<std::vector<std::string>> BuildUninstallPlan() {
  return {{"stop", kServiceName}, {"delete", kServiceName}};
}

std::vector<std::vector<std::string>> BuildStartPlan() { return {{"start", kServiceName}}; }

std::vector<std::vector<std::string>> BuildStopPlan() { return {{"stop", kServiceName}}; }

std::vector<std::vector<std::string>> BuildQueryPlan() { return {{"query", kServiceName}}; }

std::string ServiceUsage() {
  return
      "用法：\n"
      "  nycdesk_unlock_service.exe install [--exe <可执行文件路径>]\n"
      "  nycdesk_unlock_service.exe uninstall | start | stop | query\n"
      "  nycdesk_unlock_service.exe serve [--console] [--session N] [--key <路径>]\n"
      "\n"
      "install/uninstall 需要管理员权限；serve 由 SCM 启动时不要带 --console。\n";
}

std::string ClientUsage() {
  return
      "用法：\n"
      "  nycdesk_unlock_ctl.exe [--session N] [--key <路径>] ping\n"
      "  nycdesk_unlock_ctl.exe [--session N] [--key <路径>] key <scan> <down|up> [--mods N] [--extended]\n"
      "  nycdesk_unlock_ctl.exe [--session N] [--key <路径>] mouse move <x> <y>\n"
      "  nycdesk_unlock_ctl.exe [--session N] [--key <路径>] mouse button <left|right|middle|x1|x2> <down|up> [x y]\n"
      "  nycdesk_unlock_ctl.exe [--session N] [--key <路径>] mouse wheel <delta> [x y] [--horizontal]\n"
      "  nycdesk_unlock_ctl.exe status [--json]\n"
      "  nycdesk_unlock_ctl.exe service <on|off> [--json]\n"
      "  nycdesk_unlock_ctl.exe auto-unlock <status|on|off|forget> [--json]\n"
      "\n"
      "status 回的是 SCM 实查到的真值（running / available 两维），不是本地记忆值；\n"
      "service on|off 直接启停服务。这两条不需要会话密钥：服务停着的时候也要能查、能拉起。\n"
      "auto-unlock 管的是「锁屏时自动输入已存密码」的开关与状态（enabled / learned / available / stale）：\n"
      "  开关默认关；打开后要先用主控端手动解锁成功一次，宿主才会把这次的口令加密记下来。\n"
      "  forget 清掉已学密码（改过 Windows 口令之后用）：之后要重新打开开关并再手动解锁一次。\n"
      "\n"
      "退出码：0 成功 / 2 用法错误 / 3 服务不可达 / 4 认证失败或需要管理员权限 / 5 请求被拒。\n";
}

namespace {

// 服务是单实例，一次只允许一条锁屏共享（锁屏只有一个安全桌面），所以进程级一个变量就够。
std::string g_lock_share_token;

}  // namespace

void SetCurrentLockShareToken(const std::string& token) {
  g_lock_share_token = IsValidLockShareToken(token) ? token : std::string();
}

std::string CurrentLockShareToken() { return g_lock_share_token; }

}  // namespace unlock
}  // namespace nycdesk