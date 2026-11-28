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
  } else {
    return Invalid("未知命令：" + command);
  }
  for (std::size_t index = 1; index < args.size(); ++index) {
    const std::string& item = args[index];
    if (item == "--console" && request.command == ControlCommand::Serve) {
      request.console = true;
    } else if (item == "--exe" && request.command == ControlCommand::Install && index + 1 < args.size()) {
      request.exe_path = args[++index];
    } else if (item == "--session" && index + 1 < args.size()) {
      if (!ParseSession(args[index + 1], &request.session_id)) {
        return Invalid("--session 必须是 0..65535 的整数");
      }
      ++index;
    } else if (item == "--key" && index + 1 < args.size()) {
      request.key_path = args[++index];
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
      "\n"
      "退出码：0 成功 / 2 用法错误 / 3 服务不可达 / 4 认证失败 / 5 请求被拒。\n";
}

}  // namespace unlock
}  // namespace nycdesk
