// socket_linux 套件：loopback 建连 / 收发 / 超时 / 关闭后行为。
//
// 全部在本机 127.0.0.1 上跑，不需要外部网络或 Linux 桌面：这是 W3 里能真实验证的传输层部分。
// 期望的语义直接来自 transport/net.hpp 的头部契约（Timeout 是空轮询、Close 幂等、
// Close 之后任何方法都不得崩溃）。

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::Status;
using nycdesk::transport::Dial;
using nycdesk::transport::Endpoint;
using nycdesk::transport::Listener;
using nycdesk::transport::OpenListener;
using nycdesk::transport::Socket;

Endpoint Loopback(std::uint16_t port) {
  Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", "127.0.0.1");
  endpoint.port = port;
  return endpoint;
}

ByteSpan AsBytes(const char* text, std::size_t size) {
  return nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(text), size);
}

}  // namespace

// 端口 0 → bound_port 给出内核分配的真实端口；建连后双向收发必须逐字节一致。
TEST(socket_linux_loopback_roundtrip) {
  Listener* listener = nullptr;
  CHECK_EQ(OpenListener("127.0.0.1", 0, &listener), Status::Ok);
  if (listener == nullptr) {
    return;
  }
  CHECK_NE(listener->bound_port(), static_cast<std::uint16_t>(0));

  Socket* client = nullptr;
  CHECK_EQ(Dial(Loopback(listener->bound_port()), 2000, &client), Status::Ok);
  Socket* server = nullptr;
  CHECK_EQ(listener->Accept(&server, 2000), Status::Ok);
  if (client == nullptr || server == nullptr) {
    delete client;
    delete server;
    delete listener;
    return;
  }

  CHECK_EQ(client->SetTimeout(2000, 2000), Status::Ok);
  CHECK_EQ(server->SetTimeout(2000, 2000), Status::Ok);
  CHECK_EQ(client->SetNoDelay(true), Status::Ok);
  CHECK_EQ(server->SetKeepAlive(true), Status::Ok);

  CHECK_EQ(client->Send(AsBytes("ping", 4)), Status::Ok);
  char buffer[8] = {0};
  std::size_t got = 0;
  CHECK_EQ(server->Recv(buffer, sizeof(buffer), &got), Status::Ok);
  CHECK_EQ(got, static_cast<std::size_t>(4));
  CHECK(std::memcmp(buffer, "ping", 4) == 0);

  CHECK_EQ(server->Send(AsBytes("pong", 4)), Status::Ok);
  got = 0;
  CHECK_EQ(client->Recv(buffer, sizeof(buffer), &got), Status::Ok);
  CHECK_EQ(got, static_cast<std::size_t>(4));
  CHECK(std::memcmp(buffer, "pong", 4) == 0);

  delete server;
  delete client;
  delete listener;
}

// 没有待接受连接时，Accept 必须在超时后返回 Timeout（空轮询语义）。
// 失败时 out 一律被置空：调用方不必先自己初始化，就能在同一条路径上处理
// 「超时」「已经关闭」「就绪但被别人抢了」三种情况而不会 delete 到野指针。
TEST(socket_linux_accept_times_out) {
  Listener* listener = nullptr;
  CHECK_EQ(OpenListener("127.0.0.1", 0, &listener), Status::Ok);
  if (listener == nullptr) {
    return;
  }
  Socket* accepted = nullptr;
  CHECK_EQ(listener->Accept(&accepted, 50), Status::Timeout);
  CHECK(accepted == nullptr);
  delete accepted;
  delete listener;
}

// 连一个已关闭的本地端口：应立即失败为 IoError，而不是挂到超时。
TEST(socket_linux_dial_refused_is_io_error) {
  Listener* listener = nullptr;
  CHECK_EQ(OpenListener("127.0.0.1", 0, &listener), Status::Ok);
  if (listener == nullptr) {
    return;
  }
  const std::uint16_t port = listener->bound_port();
  delete listener;

  Socket* client = nullptr;
  CHECK_EQ(Dial(Loopback(port), 2000, &client), Status::IoError);
  CHECK(client == nullptr);
  delete client;
}

// Close 幂等；Close 之后的 Send/Recv 返回 IoError 而不是崩溃或阻塞。
TEST(socket_linux_closed_socket_is_inert) {
  Listener* listener = nullptr;
  CHECK_EQ(OpenListener("127.0.0.1", 0, &listener), Status::Ok);
  if (listener == nullptr) {
    return;
  }
  Socket* client = nullptr;
  CHECK_EQ(Dial(Loopback(listener->bound_port()), 2000, &client), Status::Ok);
  if (client == nullptr) {
    delete listener;
    return;
  }
  client->Close();
  client->Close();  // 幂等

  char buffer[4] = {0};
  std::size_t got = 99;
  CHECK_EQ(client->Send(AsBytes("x", 1)), Status::IoError);
  CHECK_EQ(client->Recv(buffer, sizeof(buffer), &got), Status::IoError);
  CHECK_EQ(got, static_cast<std::size_t>(0));

  delete client;
  delete listener;
}

// 参数校验：空指针 / 空 host 必须是 InvalidArgument，并且不写 out。
TEST(socket_linux_rejects_invalid_arguments) {
  Listener* listener = nullptr;
  CHECK_EQ(OpenListener(nullptr, 0, &listener), Status::InvalidArgument);
  CHECK_EQ(OpenListener("127.0.0.1", 0, nullptr), Status::InvalidArgument);

  Endpoint empty{};
  Socket* client = nullptr;
  CHECK_EQ(Dial(empty, 100, &client), Status::InvalidArgument);
  CHECK(client == nullptr);
  CHECK_EQ(Dial(Loopback(1), 100, nullptr), Status::InvalidArgument);
}
