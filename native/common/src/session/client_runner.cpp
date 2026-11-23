// Client 运行器实现：发送节奏 + 回声校验 + RTT 分位数。
//
// 发送策略：最多 `kMaxInFlight` 条未确认消息在途。为什么要限：
//   一次性把 1000 条全塞进发送队列，测到的是"本地缓冲"，不是链路 —— 而且很容易撞上
//   队列上限返回 Busy（那是正确行为，但会让联调看起来像失败）。在途窗口让收发互相咬合，
//   顺带把 TCP 流量控制真正跑起来。

#include "nycdesk/session/client_runner.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/protocol_codec_gen.hpp"

namespace nycdesk {
namespace session {
namespace {

using transport::Channel;

constexpr std::uint32_t kMaxInFlight = 64;

std::uint64_t NowMs(Clock& clock) { return clock.NowUs() / 1000u; }

struct RttSamples {
  std::vector<std::uint32_t> values_us;

  void Add(std::uint64_t sent_us, std::uint64_t now_us) {
    if (now_us < sent_us) {
      values_us.push_back(0);
      return;
    }
    values_us.push_back(static_cast<std::uint32_t>(now_us - sent_us));
  }

  // 分位数用最近秩法；样本为空时返回 0（不能让打印炸掉）。
  std::uint32_t Percentile(double ratio) const {
    if (values_us.empty()) {
      return 0;
    }
    std::vector<std::uint32_t> sorted = values_us;
    std::sort(sorted.begin(), sorted.end());
    std::size_t index = static_cast<std::size_t>(ratio * static_cast<double>(sorted.size()));
    if (index >= sorted.size()) {
      index = sorted.size() - 1;
    }
    return sorted[index];
  }
};

}  // namespace

Status RunClient(const ClientConfig& config) {
  SteadyClock clock;
  const transport::Endpoint endpoint = config.endpoint;
  const std::uint32_t connect_timeout_ms = config.channel.connect_timeout_ms;
  auto dial = [endpoint, connect_timeout_ms](transport::Socket** out) -> Status {
    return transport::DialTcp(endpoint, connect_timeout_ms, out);
  };
  std::unique_ptr<Channel> channel = transport::MakeMessageChannel(dial, config.channel, clock);

  if (config.oversize_probe) {
    // 反证：超过上限的载荷必须被**本地**拒收（不是发出去让对端崩）。
    const std::size_t size = static_cast<std::size_t>(config.channel.max_message_bytes) + 1u;
    std::vector<std::uint8_t> oversize(size, 0x5A);
    // 先等链路建起来，否则 SendMessage 会因为在 Connecting 而入队/被拒，测不出真实路径。
    for (int round = 0; round < 200 && channel->state() != transport::ChannelState::Open; ++round) {
      (void)channel->Tick(NowMs(clock));
    }
    const Status sent = channel->SendMessage(MakeSpan(oversize.data(), oversize.size()));
    if (sent != Status::InvalidArgument) {
      std::fprintf(stderr, "oversize: 期望 InvalidArgument，实际 %s\n", StatusName(sent));
      return Status::Internal;
    }
    std::printf("{\"oversize\":\"rejected\",\"limit\":%u,\"probe\":%zu}\n",
                static_cast<unsigned>(config.channel.max_message_bytes), size);
    std::fflush(stdout);
    channel->Close();
    return Status::Ok;
  }

  const std::uint64_t start_ms = NowMs(clock);
  std::vector<std::uint64_t> sent_us(config.count, 0);
  RttSamples rtt;
  std::uint32_t next_to_send = 0;
  std::uint32_t received = 0;
  std::uint32_t expected_seq = 0;
  bool ordered = true;

  while (received < config.count) {
    const std::uint64_t now_ms = NowMs(clock);
    if (now_ms - start_ms > config.timeout_ms) {
      std::fprintf(stderr, "client: 超时（已收 %u/%u）\n", received, config.count);
      return Status::Timeout;
    }
    const Status ticked = channel->Tick(now_ms);
    if (!IsOk(ticked) && ticked != Status::Timeout) {
      // Tick 的 IoError 在重连场景里是正常中间态（channel 会自己重试），只有终态才致命。
      if (channel->state() == transport::ChannelState::Closed) {
        std::fprintf(stderr, "client: 通道已关闭（%s）\n", StatusName(ticked));
        return ticked;
      }
    }

    // 补足在途窗口。
    while (next_to_send < config.count && next_to_send - received < kMaxInFlight) {
      protocol::Input message{};
      message.kind = protocol::InputKind::Key;
      message.seq = next_to_send;
      message.down = true;
      message.scan_code = static_cast<std::uint16_t>(0x001Eu);  // A 键：契约 §4 的非扩展例子
      const std::string encoded = protocol::EncodeInput(message);
      const Status sent = channel->SendMessage(
          MakeSpan(reinterpret_cast<const std::uint8_t*>(encoded.data()), encoded.size()));
      if (sent == Status::Busy) {
        break;  // 队列满：下一拍再试（Busy 的正常反应，不是错误）
      }
      if (!IsOk(sent)) {
        std::fprintf(stderr, "client: 发送失败（%s）\n", StatusName(sent));
        return sent;
      }
      sent_us[next_to_send] = clock.NowUs();
      ++next_to_send;
    }

    std::vector<std::uint8_t> incoming;
    while (true) {
      const Status polled = channel->PollMessage(&incoming);
      if (polled == Status::NotFound) {
        break;
      }
      if (!IsOk(polled)) {
        std::fprintf(stderr, "client: 接收失败（%s）\n", StatusName(polled));
        return polled;
      }
      const std::string_view body(reinterpret_cast<const char*>(incoming.data()), incoming.size());
      protocol::Input echo{};
      if (!protocol::DecodeInput(body, &echo)) {
        std::fprintf(stderr, "client: 回声无法解码（%zu 字节）\n", incoming.size());
        return Status::Internal;
      }
      if (echo.seq != expected_seq) {
        ordered = false;
        std::fprintf(stderr, "client: 顺序错乱（期望 seq=%u，实际 %u）\n", expected_seq, echo.seq);
      }
      if (static_cast<std::size_t>(echo.seq) < sent_us.size()) {
        rtt.Add(sent_us[echo.seq], clock.NowUs());
      }
      ++expected_seq;
      ++received;
      if (received == config.count) {
        break;
      }
    }
  }

  const transport::ChannelStats stats = channel->stats();
  std::printf(
      "{\"client\":\"done\",\"sent\":%u,\"received\":%u,\"ordered\":%s,"
      "\"rtt_us\":{\"p50\":%u,\"p95\":%u,\"max\":%u},\"reconnects\":%llu,\"timeouts\":%llu}\n",
      next_to_send, received, ordered ? "true" : "false", rtt.Percentile(0.50), rtt.Percentile(0.95),
      rtt.Percentile(1.0), static_cast<unsigned long long>(stats.reconnects),
      static_cast<unsigned long long>(stats.timeouts));
  std::fflush(stdout);
  channel->Close();
  if (!ordered) {
    return Status::Internal;
  }
  return Status::Ok;
}

}  // namespace session
}  // namespace nycdesk
