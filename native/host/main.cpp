// 被控端薄壳（P1-3）。**只解析 flag 并调用 RunHost**，不含任何业务判断。
//
// 为什么薄：宿主是长期驻留进程，逻辑一旦写在 main() 里就不可测、不可复用。
// 会话/传输的全部行为都在 common 的 runner + channel 里（那些有单测），
// 这里只做「命令行 → 配置结构体」的翻译，坏了也只是参数错。

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "nycdesk/common/status.hpp"
#include "nycdesk/session/host_runner.hpp"

namespace {

void PrintUsage() {
  std::printf(
      "用法: nycdesk_host [选项]\n"
      "  --listen <addr:port>   监听地址（默认 127.0.0.1:0，0 = 内核分配端口）\n"
      "  --print-port           启动后打印真实端口（联调脚本读这一行）\n"
      "  --echo-input           P1-3 联调：收到 Input 解码后再编码回发\n"
      "  --max-messages <N>     处理 N 条后退出（0 = 不限，默认 0）\n"
      "  --print-state          每轮打印通道状态（诊断用）\n"
      "  --help                 显示本帮助\n");
}

bool ParseListen(const char* text, nycdesk::session::HostConfig* config) {
  const char* colon = std::strrchr(text, ':');
  if (colon == nullptr || colon == text) {
    return false;
  }
  const std::size_t host_length = static_cast<std::size_t>(colon - text);
  if (host_length >= sizeof(config->bind_addr)) {
    return false;
  }
  std::memcpy(config->bind_addr, text, host_length);
  config->bind_addr[host_length] = '\0';
  const long port = std::strtol(colon + 1, nullptr, 10);
  if (port < 0 || port > 65535) {
    return false;
  }
  config->port = static_cast<std::uint16_t>(port);
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  nycdesk::session::HostConfig config;
  for (int index = 1; index < argc; ++index) {
    const char* flag = argv[index];
    if (std::strcmp(flag, "--help") == 0) {
      PrintUsage();
      return 0;
    }
    if (std::strcmp(flag, "--listen") == 0 && index + 1 < argc) {
      if (!ParseListen(argv[++index], &config)) {
        std::fprintf(stderr, "--listen 需要 <addr:port>，收到: %s\n", argv[index]);
        return 2;
      }
      continue;
    }
    if (std::strcmp(flag, "--print-port") == 0) {
      config.print_port = true;
      continue;
    }
    if (std::strcmp(flag, "--echo-input") == 0) {
      config.echo = true;
      continue;
    }
    if (std::strcmp(flag, "--max-messages") == 0 && index + 1 < argc) {
      config.max_messages = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--print-state") == 0) {
      continue;  // 状态行由 runner 的统计输出覆盖（P1-9 接结构化日志）
    }
    std::fprintf(stderr, "未知选项: %s（--help 看用法）\n", flag);
    return 2;
  }

  const nycdesk::Status status = nycdesk::session::RunHost(config);
  if (!nycdesk::IsOk(status)) {
    std::fprintf(stderr, "host: 退出（%s）\n", nycdesk::StatusName(status));
    return 1;
  }
  return 0;
}
