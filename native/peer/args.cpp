#include "args.hpp"

#include <cstddef>
#include <string>
#include <utility>

namespace nycdesk {
namespace peer {
namespace {

constexpr const char kUsage[] =
    "用法: nycdesk_peer <模式> [参数]\n"
    "  --listen <ip:port>   监听并等待一个对端（只回声，不注入本机键鼠）\n"
    "  --connect <ip:port>  连接对端，发送 8 条输入并等回声\n"
    "  --both <port>        同进程内先监听 127.0.0.1:<port> 再自连（自检入口）\n"
    "  --help               显示本帮助\n";

ParseResult MakeError(std::string message) {
  ParseResult result;
  result.status = ParseStatus::Error;
  result.error = std::move(message);
  return result;
}

// 只接受纯十进制数字：不用 strtoul，避免 " 80"、"+80"、"80x" 这类输入被静默接受。
bool ParsePort(const std::string& text, std::uint16_t* port, std::string* error) {
  if (text.empty()) {
    *error = "端口为空";
    return false;
  }
  if (text.size() > 5) {
    *error = "端口超出 1..65535: " + text;
    return false;
  }
  unsigned long value = 0;
  for (const char ch : text) {
    if (ch < '0' || ch > '9') {
      *error = "端口不是数字: " + text;
      return false;
    }
    value = value * 10 + static_cast<unsigned long>(ch - '0');
  }
  if (value == 0 || value > 65535) {
    *error = "端口超出 1..65535: " + text;
    return false;
  }
  *port = static_cast<std::uint16_t>(value);
  return true;
}

bool ParseEndpoint(const std::string& text, PeerOptions* options, std::string* error) {
  const std::size_t colon = text.rfind(':');
  if (colon == std::string::npos || colon == 0) {
    *error = "需要 <ip:port>，收到: " + text;
    return false;
  }
  const std::string host = text.substr(0, colon);
  // transport::Endpoint::host 是 char[64]；这里提前拒绝，避免运行时被截断。
  if (host.size() >= 64) {
    *error = "地址过长（上限 63 字节）: " + host;
    return false;
  }
  options->address = host;
  return ParsePort(text.substr(colon + 1), &options->port, error);
}

}  // namespace

const char* UsageText() { return kUsage; }

ParseResult ParseArgs(int argc, const char* const* argv) {
  ParseResult result;
  int mode_count = 0;

  for (int index = 1; index < argc; ++index) {
    const std::string arg = argv[index] != nullptr ? argv[index] : "";
    if (arg == "--help") {
      result.status = ParseStatus::Help;
      return result;
    }

    const bool listen = arg == "--listen";
    const bool connect = arg == "--connect";
    const bool both = arg == "--both";
    if (!listen && !connect && !both) {
      if (!arg.empty() && arg[0] == '-') {
        return MakeError("未知选项: " + arg);
      }
      return MakeError("多余的位置参数: " + (arg.empty() ? "<空>" : arg));
    }

    if (index + 1 >= argc) {
      return MakeError("选项 " + arg + " 缺少取值");
    }
    const std::string value = argv[++index] != nullptr ? argv[index] : "";
    if (++mode_count > 1) {
      return MakeError("只能指定一个模式（--listen / --connect / --both）");
    }

    PeerOptions options;
    std::string error;
    if (both) {
      options.mode = PeerMode::Both;
      options.address = "127.0.0.1";
      if (!ParsePort(value, &options.port, &error)) {
        return MakeError(arg + " " + error);
      }
    } else {
      options.mode = listen ? PeerMode::Listen : PeerMode::Connect;
      if (!ParseEndpoint(value, &options, &error)) {
        return MakeError(arg + " " + error);
      }
    }
    result.options = options;
  }

  if (mode_count == 0) {
    return MakeError("必须指定 --listen / --connect / --both 之一（--help 看用法）");
  }
  result.status = ParseStatus::Ok;
  return result;
}

}  // namespace peer
}  // namespace nycdesk
