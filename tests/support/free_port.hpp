// 取一个本机空闲端口（进程内监听与客户端在同一个测试进程里配对用）。
//
// 为什么抽到 support：ffi_host_proc.hpp（起真 host 前先占端口，避免 `test|port0`
// 实例锁撞车）与 ffi_lifecycle_test.cpp 各写了一份逐行相同的实现，dup 门禁把它们
// 算成重复块；两处口径必须一致，否则一处改成 bind 失败即报错、另一处仍静默返回 0。

#ifndef NYCDESK_TESTS_FREE_PORT_HPP_
#define NYCDESK_TESTS_FREE_PORT_HPP_

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>

namespace nycdesk {
namespace test {

inline std::uint16_t PickFreePort() {
  WSADATA wsa{};
  const bool started = ::WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
  std::uint16_t port = 0;
  SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (sock != INVALID_SOCKET) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
      sockaddr_in bound{};
      int length = sizeof(bound);
      if (::getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &length) == 0) {
        port = ::ntohs(bound.sin_port);
      }
    }
    ::closesocket(sock);
  }
  if (started) {
    ::WSACleanup();
  }
  return port;
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_FREE_PORT_HPP_
