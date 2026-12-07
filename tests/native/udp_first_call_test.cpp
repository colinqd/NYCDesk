// 「第一次网络调用就是 UDP」的探针（NYCD-164）。
//
// 为什么要一个独立进程：Winsock 的 getaddrinfo/socket 在 WSAStartup 之前一律失败，
// 而这个缺陷只在"UDP 是进程里第一条网络调用"时出现 —— 在跑了几十条用例的
// nycdesk_tests 里，前面的 TCP 用例早就把网络层初始化了，缺陷永远看不见。
// 现场形态正是主控端先打洞、后拨 TCP（`ClientRunner` 的打洞分支在 DialSession 之前），
// 症状是 `本端开不出 UDP socket`，看起来像端口被占。
//
// 判据：退出码 0 = 首次调用就能开出一条 UDP socket；1 = 现在还是坏的那种形状。

#include <cstdio>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/udp_socket.hpp"

int main() {
  nycdesk::transport::UdpSocket* socket = nullptr;
  const nycdesk::Status status = nycdesk::transport::OpenUdpSocket("127.0.0.1", 0, &socket);
  std::printf("udp_first_call status=%s port=%u\n", nycdesk::StatusName(status),
              socket == nullptr ? 0u : static_cast<unsigned>(socket->bound_port()));
  std::fflush(stdout);
  const bool ok = nycdesk::IsOk(status) && socket != nullptr;
  delete socket;
  return ok ? 0 : 1;
}
