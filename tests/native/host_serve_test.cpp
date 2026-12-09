// 长驻宿主的**服务属性**：监听在会话之间不关闭（NYCD-202）。
//
// 事故事实：直连的第一次连接与第二次连接之间只隔「有没有确认框」——
// 已信任地址不再弹窗，探测（只看证书的 TLS 握手）一结束就立刻拨会话，于是那第二条 TCP
// 落在上一场会话的收尾窗口里。旧实现每条会话结束都会 closesocket(listener)，并在失败后
// 先睡 200ms 起翻倍的退避再重开，排队中的第二条连接直接被 RST，客户端看到
// `SSLHandshakeException: connection closed` / `Connection refused`。
//
// 这条用例只钉一个**结构事实**：第一场会话（这里用一条连上就关的探测连接代表）结束后
// 30ms，同一个端口仍然能把第二条连接接进 backlog。旧实现里那 30ms 落在关端口+退避的窗口里。

#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>

#include "mini_test.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/transport/net.hpp"

namespace {

using nycdesk::Status;
using nycdesk::session::HostConfig;
using nycdesk::session::RunHostServe;
using nycdesk::transport::Endpoint;
using nycdesk::transport::Listener;
using nycdesk::transport::Socket;

std::uint16_t ReserveFreePort() {
  Listener* probe = nullptr;
  if (!nycdesk::IsOk(nycdesk::transport::OpenListener("127.0.0.1", 0, &probe)) || probe == nullptr) {
    return 0;
  }
  const std::uint16_t port = probe->bound_port();
  probe->Close();
  delete probe;
  return port;
}

Endpoint Loopback(std::uint16_t port) {
  Endpoint endpoint{};
  std::strncpy(endpoint.host, "127.0.0.1", sizeof(endpoint.host) - 1);
  endpoint.port = port;
  return endpoint;
}

Socket* DialOnce(const Endpoint& endpoint, std::uint32_t timeout_ms) {
  Socket* socket = nullptr;
  const Status dialed = nycdesk::transport::Dial(endpoint, timeout_ms, &socket);
  if (!nycdesk::IsOk(dialed)) {
    if (socket != nullptr) {
      socket->Close();
      delete socket;
    }
    return nullptr;
  }
  return socket;
}

}  // namespace

TEST(host_serve_listener_survives_between_sessions) {
  const std::uint16_t port = ReserveFreePort();
  CHECK(port != 0);
  if (port == 0) {
    return;
  }
  HostConfig config;
  std::strncpy(config.bind_addr, "127.0.0.1", sizeof(config.bind_addr) - 1);
  config.port = port;
  config.print_port = false;
  config.echo_only = true;
  config.require_code = "310002";
  config.allow_unauthenticated = false;
  std::atomic<bool> stop{false};
  config.stop_requested = &stop;
  std::atomic<Status> result{Status::Internal};
  std::thread host([&config, &result]() { result.store(RunHostServe(config, true, 2000)); });

  const Endpoint endpoint = Loopback(port);
  Socket* probe = nullptr;
  for (int attempt = 0; attempt < 60 && probe == nullptr; ++attempt) {
    probe = DialOnce(endpoint, 100);
    if (probe == nullptr) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
  CHECK(probe != nullptr);
  if (probe == nullptr) {
    stop.store(true);
    host.join();
    return;
  }
  // 探测连接：宿主把它记成一次「认证前离开」（session.cancelled），不是失败。旧实现
  // 从这里开始关监听、睡 200ms 退避；新实现只是回到同一个 listener 继续 Accept。
  probe->Close();
  delete probe;

  // 第二条连接 = App 的「已信任地址再连」：探测一关就立刻拨，不带任何人为延迟。
  // 两个失败形态都要抓：端口已经关 → Dial 不 Ok；连接排进了旧 listener 的 backlog 但
  // 监听随后被 closesocket → 内核回 RST，读第一拍拿到 IoError。所以除了 Dial，还要读一次。
  Socket* session = DialOnce(endpoint, 2000);
  CHECK(session != nullptr);
  if (session != nullptr) {
    (void)session->SetTimeout(1500, 1500);
    std::uint8_t byte = 0;
    std::size_t got = 0;
    const Status read = session->Recv(&byte, sizeof(byte), &got);
    // 宿主已接受这条连接、正在等 SRP hello：Recv 只能是 Timeout（安静地等）。
    // IoError / NotFound = 连接已经被对面关掉（旧实现的会话语义）。
    CHECK_EQ(read, Status::Timeout);
    session->Close();
    delete session;
  }
  // 先置停止位再收尾：宿主在会话循环的每一拍检查它，最后一场会话以 Ok 收工
  // （「外部要求停」本来就不是失败），于是 final status 也能钉住。
  stop.store(true);
  host.join();
  CHECK_EQ(result.load(), Status::Ok);
}
