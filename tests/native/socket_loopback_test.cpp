// 真实 socket 的回环用例：监听 / 建连 / accept / 收发 / 超时 / 幂等关闭。
//
// 为什么必须有这一条：`transport_contract` 用的是假后端（它验的是 common 的契约逻辑），
// 而平台侧的 listen_tcp / connect_tcp 一直是**没有任何单测**的 —— 那些代码只在真机
// 联调里被跑过。结果是「把平台 socket 骨架合并/搬迁」这类改动没有可以自证的东西。
//
// 只用回环地址与内核分配的端口（port = 0）：不占固定端口、不依赖外网、可以和别的用例并行。

#include <cstdint>
#include <cstring>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/transport/net.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::Status;
using nycdesk::transport::Endpoint;
using nycdesk::transport::Listener;
using nycdesk::transport::Socket;

constexpr std::uint32_t kTimeoutMs = 3000;

// 收发一条固定字符串并逐字节比对：长度对但内容错（分片边界、CRLF）也要抓出来。
void ExpectEcho(Socket* sender, Socket* receiver, const char* text) {
  const std::size_t size = std::strlen(text);
  CHECK_EQ(sender->Send(nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(text), size)),
           Status::Ok);
  std::uint8_t buffer[64] = {0};
  std::size_t got = 0;
  // 回环上不保证一次读完，所以按「读满 size 字节」循环（正是真实调用方要做的事）。
  while (got < size) {
    const Status read = receiver->Recv(buffer + got, sizeof(buffer) - got, &got);
    CHECK_EQ(read, Status::Ok);
    if (!nycdesk::IsOk(read)) {
      return;
    }
  }
  CHECK_EQ(std::string(reinterpret_cast<const char*>(buffer), size), std::string(text));
}

}  // namespace

TEST(socket_loopback_listen_dial_accept_and_echo) {
  Listener* listener = nullptr;
  CHECK_EQ(nycdesk::transport::OpenListener("127.0.0.1", 0, &listener), Status::Ok);
  CHECK(listener != nullptr);
  if (listener == nullptr) {
    return;
  }
  const std::uint16_t port = listener->bound_port();
  // 端口 0 的语义是「内核分配」，这里断言它真的被回填成非 0，否则客户端无处可连。
  CHECK(port != 0);

  Endpoint endpoint{};
  std::strncpy(endpoint.host, "127.0.0.1", sizeof(endpoint.host) - 1);
  endpoint.port = port;
  Socket* client = nullptr;
  CHECK_EQ(nycdesk::transport::Dial(endpoint, kTimeoutMs, &client), Status::Ok);
  CHECK(client != nullptr);
  if (client == nullptr) {
    listener->Close();
    delete listener;
    return;
  }

  Socket* server = nullptr;
  CHECK_EQ(listener->Accept(&server, kTimeoutMs), Status::Ok);
  CHECK(server != nullptr);
  if (server != nullptr) {
    ExpectEcho(client, server, "nycdesk-loopback");
    ExpectEcho(server, client, "back");
    server->Close();
    delete server;
  }
  client->Close();
  delete client;
  listener->Close();
  delete listener;
}

TEST(socket_loopback_accept_timeout_is_timeout) {
  Listener* listener = nullptr;
  CHECK_EQ(nycdesk::transport::OpenListener("127.0.0.1", 0, &listener), Status::Ok);
  if (listener == nullptr) {
    return;
  }
  Socket* pending = nullptr;
  // 没有任何人连进来：超时必须是 Timeout（空轮询语义），不是 IoError，也不能阻塞住。
  CHECK_EQ(listener->Accept(&pending, 50), Status::Timeout);
  // 契约的另一半：失败时 *out 保持 nullptr，调用方不必再判一次。
  CHECK(pending == nullptr);
  listener->Close();
  delete listener;
}

TEST(socket_loopback_dial_refused_is_io_error) {
  // 先占一个端口再关掉，保证它上面没有人监听（比猜一个「应该没人用」的端口可靠）。
  Listener* listener = nullptr;
  CHECK_EQ(nycdesk::transport::OpenListener("127.0.0.1", 0, &listener), Status::Ok);
  if (listener == nullptr) {
    return;
  }
  const std::uint16_t port = listener->bound_port();
  listener->Close();
  delete listener;

  Endpoint endpoint{};
  std::strncpy(endpoint.host, "127.0.0.1", sizeof(endpoint.host) - 1);
  endpoint.port = port;
  Socket* client = nullptr;
  const Status dialed = nycdesk::transport::Dial(endpoint, 200, &client);
  // 这里只断言「不是 Ok 且不交出句柄」，不钉具体错误码：**实测两端不同** ——
  // Linux 的 connect 立刻拿到 ECONNREFUSED → IoError；Windows 的非阻塞 connect 先回
  // WSAEWOULDBLOCK，拒绝在等待那一步才出现，于是被归到 Timeout。
  // 这是既有行为（本次没有改），要统一得先决定「拒绝算失败还是算超时」，见报告。
  CHECK(!nycdesk::IsOk(dialed));
  CHECK(client == nullptr);
  std::printf("  dial refused -> %s\n", nycdesk::StatusName(dialed));
}

TEST(socket_loopback_close_is_idempotent) {
  Listener* listener = nullptr;
  CHECK_EQ(nycdesk::transport::OpenListener("127.0.0.1", 0, &listener), Status::Ok);
  if (listener == nullptr) {
    return;
  }
  listener->Close();
  listener->Close();  // 幂等：析构里还会再关一次
  delete listener;
}
