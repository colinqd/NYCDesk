// Host 运行器实现。刻意保持"薄"：所有可靠性都在 transport 层，这里只做 IO 编排。

#include "nycdesk/session/host_runner.hpp"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/transport/socket.hpp"

namespace nycdesk {
namespace session {
namespace {

using transport::Channel;
using transport::Listener;
using transport::Socket;

std::uint64_t NowMs(Clock& clock) { return clock.NowUs() / 1000u; }

}  // namespace

Status RunHost(const HostConfig& config) {
  Listener* listener = nullptr;
  Status status = transport::OpenListener(config.bind_addr, config.port, &listener);
  if (!IsOk(status)) {
    std::fprintf(stderr, "host: 监听 %s:%u 失败（%s）\n", config.bind_addr, static_cast<unsigned>(config.port),
                 StatusName(status));
    return status;
  }
  std::unique_ptr<Listener> owned_listener(listener);
  // 端口 0 时这里打印的是**内核分配的真实端口**：联调脚本靠它拿到端口，不靠猜。
  if (config.print_port) {
    std::printf("port=%u\n", static_cast<unsigned>(owned_listener->bound_port()));
    std::fflush(stdout);
  }

  SteadyClock clock;
  Socket* raw_socket = nullptr;
  // 接受一条连接。超时只是"还没人来"，继续等；联调脚本会在超时后判定失败并杀进程。
  while (true) {
    status = owned_listener->Accept(&raw_socket, 500);
    if (IsOk(status)) {
      break;
    }
    if (status != Status::Timeout) {
      std::fprintf(stderr, "host: accept 失败（%s）\n", StatusName(status));
      return status;
    }
  }
  std::unique_ptr<Channel> channel = transport::MakeConnectedChannel(
      std::unique_ptr<Socket>(raw_socket), config.channel, clock);

  std::uint32_t handled = 0;
  std::vector<std::uint8_t> incoming;
  while (config.max_messages == 0 || handled < config.max_messages) {
    const std::uint64_t now_ms = NowMs(clock);
    (void)channel->Tick(now_ms);

    const Status polled = channel->PollMessage(&incoming);
    if (polled == Status::NotFound) {
      if (channel->state() == transport::ChannelState::Closed) {
        // 对端正常关闭：按"跑完"处理（不是错误 —— 联调脚本发完就退）。
        return Status::Ok;
      }
      continue;
    }
    if (!IsOk(polled)) {
      std::fprintf(stderr, "host: 接收失败（%s）\n", StatusName(polled));
      return polled;
    }

    // 解码：坏消息**不能**让宿主退出（一个畸形包就打掉被控端 = 拒绝服务），只丢弃并计数。
    const std::string_view body(reinterpret_cast<const char*>(incoming.data()), incoming.size());
    protocol::Input input{};
    if (!protocol::DecodeInput(body, &input)) {
      std::fprintf(stderr, "host: 丢弃一条无法解码的消息（%zu 字节）\n", incoming.size());
      continue;
    }
    if (config.echo) {
      // 解码后再编码：这一来一回就是 P1-3 要验的"协议闭环"。
      const std::string encoded = protocol::EncodeInput(input);
      const Status sent = channel->SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(encoded.data()),
                                                         encoded.size()));
      if (!IsOk(sent)) {
        std::fprintf(stderr, "host: 回声失败（%s）\n", StatusName(sent));
        return sent;
      }
    }
    ++handled;
  }
  // 退出前把最后一条回声刷出去：SendMessage 只是入队，真正写 socket 在 Tick 里。
  // 一次 Tick 就够（FlushLocked 会把整个发送缓冲一次写完），关连接时内核会把已写数据发完再 FIN。
  (void)channel->Tick(NowMs(clock));
  const transport::ChannelStats stats = channel->stats();
  std::printf("{\"host\":\"done\",\"handled\":%u,\"received\":%llu,\"sent\":%llu,\"reconnects\":%llu}\n", handled,
              static_cast<unsigned long long>(stats.messages_received),
              static_cast<unsigned long long>(stats.messages_sent),
              static_cast<unsigned long long>(stats.reconnects));
  std::fflush(stdout);
  channel->Close();
  return Status::Ok;
}

}  // namespace session
}  // namespace nycdesk
