// W2.3：peer 单二进制的命令行解析。**纯解析，不碰网络**。
//
// 为什么单独一个 TU：解析是唯一可以在无平台、无套接字的机器上完整验证的部分，
// 把这部分从 main.cpp 拆出来，参数错误（缺值/越界/未知选项）就能用单测逐条钉住，
// 而不需要起进程、占端口。

#ifndef NYCDESK_PEER_ARGS_HPP_
#define NYCDESK_PEER_ARGS_HPP_

#include <cstdint>
#include <string>

namespace nycdesk {
namespace peer {

enum class PeerMode {
  None = 0,  // 还没选模式
  Listen = 1,
  Connect = 2,
  Both = 3,  // 同进程：先监听再自连
};

enum class ParseStatus {
  Ok = 0,
  Help = 1,   // --help：main 打印用法并退出 0
  Error = 2,  // 其余错误：main 打印原因并退出 2
};

struct PeerOptions {
  PeerMode mode{PeerMode::None};
  std::string address{"127.0.0.1"};
  std::uint16_t port{0};
};

struct ParseResult {
  ParseStatus status{ParseStatus::Error};
  PeerOptions options{};
  std::string error;  // 可读原因（仅 Error 时非空）
};

// argc/argv 与 main 的口径一致（argv[0] 是程序名，被跳过）。
ParseResult ParseArgs(int argc, const char* const* argv);

// --help 的完整用法文本（以 '\n' 结尾）。
const char* UsageText();

}  // namespace peer
}  // namespace nycdesk

#endif  // NYCDESK_PEER_ARGS_HPP_
