// 主控端薄壳（P1-3）。**只解析 flag 并调用 RunClient**。
//
// `--code/--save-frame/--frames` 是 P1-4/P1-5 的入口（SRP 配对、落盘一帧 BMP、跑满 N 帧），
// 这里先接受参数并**明确拒绝**尚未实现的功能：静默忽略会让联调脚本以为功能已经生效。

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "nycdesk/common/status.hpp"
#include "nycdesk/session/client_runner.hpp"

namespace {

void PrintUsage() {
  std::printf(
      "用法: nycdesk_client [选项]\n"
      "  --host <addr>          主机地址（默认 127.0.0.1）\n"
      "  --port <port>          主机端口（必填）\n"
      "  --count <N>            发送并等回声 N 条（默认 1）\n"
      "  --timeout-ms <ms>      整轮超时（默认 15000）\n"
      "  --oversize             反证：发一条超上限消息，必须被本地拒收\n"
      "  --print-state          打印通道统计\n"
      "  --code <6 位配对码>    P1-4 起可用（当前 SRP 未接入）\n"
      "  --save-frame <path>    P1-5 起可用（当前无媒体管线）\n"
      "  --frames <N>           P1-5 起可用（当前无媒体管线）\n"
      "  --help                 显示本帮助\n");
}

// 手写而不是 strncpy：MSVC 的 C4996 会把 strncpy 当错误（/WX 下直接编译失败），
// 而 strncpy_s 是 MSVC 私有扩展（MinGW 上没有）。这段逻辑两边都能编，且**总是**补 '\0'。
void CopyHost(char* dest, std::size_t capacity, const char* source) {
  if (capacity == 0) {
    return;
  }
  std::size_t length = std::strlen(source);
  if (length >= capacity) {
    length = capacity - 1;
  }
  std::memcpy(dest, source, length);
  dest[length] = '\0';
}

}  // namespace

int main(int argc, char** argv) {
  nycdesk::session::ClientConfig config;
  CopyHost(config.endpoint.host, sizeof(config.endpoint.host), "127.0.0.1");
  config.endpoint.port = 0;

  for (int index = 1; index < argc; ++index) {
    const char* flag = argv[index];
    if (std::strcmp(flag, "--help") == 0) {
      PrintUsage();
      return 0;
    }
    if (std::strcmp(flag, "--host") == 0 && index + 1 < argc) {
      CopyHost(config.endpoint.host, sizeof(config.endpoint.host), argv[++index]);
      continue;
    }
    if (std::strcmp(flag, "--port") == 0 && index + 1 < argc) {
      config.endpoint.port = static_cast<std::uint16_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--count") == 0 && index + 1 < argc) {
      config.count = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--timeout-ms") == 0 && index + 1 < argc) {
      config.timeout_ms = static_cast<std::uint32_t>(std::strtoul(argv[++index], nullptr, 10));
      continue;
    }
    if (std::strcmp(flag, "--oversize") == 0) {
      config.oversize_probe = true;
      continue;
    }
    if (std::strcmp(flag, "--print-state") == 0) {
      config.print_state = true;
      continue;
    }
    // 未实现的功能必须显式拒绝：静默忽略会让联调脚本误以为它生效了。
    if (std::strcmp(flag, "--code") == 0 || std::strcmp(flag, "--save-frame") == 0 ||
        std::strcmp(flag, "--frames") == 0) {
      std::fprintf(stderr, "%s 尚未实现（SRP 配对属 P1-4、媒体落盘属 P1-5）\n", flag);
      return 2;
    }
    std::fprintf(stderr, "未知选项: %s（--help 看用法）\n", flag);
    return 2;
  }

  if (config.endpoint.port == 0) {
    std::fprintf(stderr, "--port 必填（宿主启动时打印 port=<N>）\n");
    return 2;
  }
  const nycdesk::Status status = nycdesk::session::RunClient(config);
  return nycdesk::IsOk(status) ? 0 : 1;
}
