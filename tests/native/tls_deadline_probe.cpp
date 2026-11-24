// P2-0.1 TLS 总超时/诊断探针（仅 Windows，配合 MSVC win_media 构建）。
//
// 三个假服务器覆盖三条最容易被「每轮重置 timeout」掩盖的路径：
//   1) Silent  —— 接受连接后不发任何字节：必须在总 deadline 内返回 Timeout；
//   2) CloseNow—— 接受后立即关闭：必须返回 IoError（对端关闭），不能误报 Timeout；
//   3) Trickle —— 逐个字节地发不完整的 TLS 记录头：慢片段不得把单次握手拖过 deadline。
//
// 成功判据同时检查状态码、耗时上界与输出指针（失败时必须保持 nullptr）。

#include <winsock2.h>
#include <ws2tcpip.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/tls.hpp"

namespace {

using nycdesk::Status;
using nycdesk::transport::DialTls;
using nycdesk::transport::Endpoint;
using nycdesk::transport::Socket;

enum class Behavior { Silent, CloseNow, Trickle };

constexpr std::uint32_t kTimeoutMs = 800;
constexpr std::int64_t kElapsedLimitMs = 2500;

std::uint16_t StartServer(Behavior behavior, std::thread* worker) {
  const SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == INVALID_SOCKET) {
    return 0;
  }
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
      ::listen(listener, 1) != 0) {
    ::closesocket(listener);
    return 0;
  }
  sockaddr_in bound{};
  int bound_length = static_cast<int>(sizeof(bound));
  if (::getsockname(listener, reinterpret_cast<sockaddr*>(&bound), &bound_length) != 0) {
    ::closesocket(listener);
    return 0;
  }
  const std::uint16_t port = ntohs(bound.sin_port);
  *worker = std::thread([listener, behavior]() {
    const SOCKET peer = ::accept(listener, nullptr, nullptr);
    if (peer == INVALID_SOCKET) {
      ::closesocket(listener);
      return;
    }
    if (behavior == Behavior::Silent) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    } else if (behavior == Behavior::Trickle) {
      // 0x16 0x03 0x01 是 TLS 记录头的前 3 字节：客户端会一直等剩下的 2 字节。
      const char bytes[3] = {0x16, 0x03, 0x01};
      for (int index = 0; index < 3; ++index) {
        ::send(peer, bytes + index, 1, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    }
    ::closesocket(peer);
    ::closesocket(listener);
  });
  return port;
}

struct Case {
  const char* name;
  Behavior behavior;
  Status expected;
};

bool RunCase(const Case& test_case) {
  std::thread worker;
  const std::uint16_t port = StartServer(test_case.behavior, &worker);
  if (port == 0) {
    std::printf("[FAIL] %s: 无法启动本地假服务器\n", test_case.name);
    return false;
  }

  Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "127.0.0.1");
  endpoint.port = port;

  Socket* socket = nullptr;
  const auto begin = std::chrono::steady_clock::now();
  const Status status = DialTls(endpoint, std::string(64, '0'), kTimeoutMs, &socket, nullptr);
  const auto elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin)
          .count();

  bool ok = status == test_case.expected;
  ok = ok && socket == nullptr;
  ok = ok && elapsed_ms < kElapsedLimitMs;
  std::printf("[%s] %s: status=%d elapsed=%lldms socket=%p\n", ok ? "PASS" : "FAIL", test_case.name,
              static_cast<int>(status), static_cast<long long>(elapsed_ms),
              static_cast<void*>(socket));
  if (worker.joinable()) {
    worker.join();
  }
  return ok;
}

// 可选成功路径：`tls_deadline_probe.exe <host> <port> <spki_pin_hex>`，连上后发/收一个回显。
int LiveCheck(const char* host, const char* port_text, const char* pin) {
  Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", host);
  endpoint.port = static_cast<std::uint16_t>(std::atoi(port_text));
  Socket* socket = nullptr;
  const Status status = DialTls(endpoint, pin, 3000, &socket, nullptr);
  if (status != Status::Ok || socket == nullptr) {
    std::printf("[FAIL] live handshake: status=%d\n", static_cast<int>(status));
    return 1;
  }
  const char message[] = "nycdesk-ping";
  const Status sent =
      socket->Send(nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(message), sizeof(message)));
  char reply[32] = {0};
  std::size_t got = 0;
  const Status received = sent == Status::Ok ? socket->Recv(reply, sizeof(reply) - 1, &got) : sent;
  socket->Close();
  delete socket;
  const bool ok = sent == Status::Ok && received == Status::Ok && got == sizeof(message) &&
                  std::memcmp(reply, message, sizeof(message)) == 0;
  std::printf("[%s] live echo: handshake=%d send=%d recv=%d bytes=%zu\n", ok ? "PASS" : "FAIL",
              static_cast<int>(status), static_cast<int>(sent), static_cast<int>(received), got);
  return ok ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  WSADATA data{};
  if (::WSAStartup(MAKEWORD(2, 2), &data) != 0) {
    std::printf("[FAIL] WSAStartup\n");
    return 1;
  }
  if (argc == 4) {
    const int result = LiveCheck(argv[1], argv[2], argv[3]);
    ::WSACleanup();
    return result;
  }
  const Case cases[] = {
      {"silent_server_times_out", Behavior::Silent, Status::Timeout},
      {"closed_server_is_io_error", Behavior::CloseNow, Status::IoError},
      {"trickled_record_head_times_out", Behavior::Trickle, Status::Timeout},
  };
  int failures = 0;
  for (const Case& test_case : cases) {
    if (!RunCase(test_case)) {
      ++failures;
    }
  }
  ::WSACleanup();
  std::printf("summary: %zu/%zu passed\n", sizeof(cases) / sizeof(cases[0]) - static_cast<std::size_t>(failures),
              sizeof(cases) / sizeof(cases[0]));
  return failures == 0 ? 0 : 1;
}
