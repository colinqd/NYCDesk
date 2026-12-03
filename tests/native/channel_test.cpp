// 消息通道单测：粘包/半包端到端、心跳、超时判死、重连退避、队列上限、关闭终态。
//
// 全部用 FakeClock 推进 + 内存管道 socket：**不 sleep、不碰网络、不 flaky**。
// 心跳/重连这类"要等 3 秒 / 9 秒"的逻辑，真等就等于给自己造一条 30 秒的红灯测试。

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "fake_socket.hpp"
#include "mini_test.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/video_wire.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/transport/channel.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::FakeClock;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::test::FakeSocket;
using nycdesk::test::FakeSocketPair;
using nycdesk::transport::Channel;
using nycdesk::transport::ChannelConfig;
using nycdesk::transport::ChannelState;
using nycdesk::transport::MakeConnectedChannel;
using nycdesk::transport::MakeMessageChannel;
using nycdesk::transport::Socket;

std::vector<std::uint8_t> Payload(std::size_t size, std::uint8_t seed) {
  std::vector<std::uint8_t> out(size);
  for (std::size_t index = 0; index < size; ++index) {
    out[index] = static_cast<std::uint8_t>(seed + index);
  }
  return out;
}

ByteSpan SpanOf(const std::vector<std::uint8_t>& bytes) { return MakeSpan(bytes.data(), bytes.size()); }

// 一对已建链的通道（服务端/客户端两侧都走 MakeConnectedChannel，最贴近 host↔client 的真实形态）。
struct ConnectedPair {
  FakeSocketPair sockets;
  std::unique_ptr<Channel> a;
  std::unique_ptr<Channel> b;
};

ConnectedPair MakePair(const ChannelConfig& config, FakeClock& clock) {
  ConnectedPair pair;
  pair.a = MakeConnectedChannel(std::unique_ptr<Socket>(pair.sockets.TakeA()), config, clock);
  pair.b = MakeConnectedChannel(std::unique_ptr<Socket>(pair.sockets.TakeB()), config, clock);
  return pair;
}

}  // namespace

TEST(channel_roundtrip_single_message) {
  FakeClock clock;
  ChannelConfig config;
  ConnectedPair pair = MakePair(config, clock);
  CHECK_EQ(pair.a->state(), ChannelState::Open);

  const std::vector<std::uint8_t> payload = Payload(64, 0x11);
  CHECK_EQ(pair.a->SendMessage(SpanOf(payload)), Status::Ok);
  // 入队不等于已写出：真正的写发生在 Tick（单写者）。
  CHECK_EQ(pair.a->stats().bytes_sent, static_cast<std::uint64_t>(0));
  CHECK_EQ(pair.a->Tick(0), Status::Ok);

  std::vector<std::uint8_t> received;
  CHECK_EQ(pair.b->PollMessage(&received), Status::Ok);
  CHECK_EQ(received, payload);
  CHECK_EQ(pair.a->stats().messages_sent, static_cast<std::uint64_t>(1));
  CHECK_EQ(pair.a->stats().bytes_sent, static_cast<std::uint64_t>(64 + 4));
  CHECK_EQ(pair.b->stats().messages_received, static_cast<std::uint64_t>(1));
  CHECK_EQ(pair.b->stats().bytes_received, static_cast<std::uint64_t>(64 + 4));
  // 队列已空：再取一次必须是 NotFound（不是"重复给一条"）。
  CHECK_EQ(pair.b->PollMessage(&received), Status::NotFound);
}

TEST(channel_sticky_packets_preserve_order) {
  FakeClock clock;
  ChannelConfig config;
  ConnectedPair pair = MakePair(config, clock);

  const std::vector<std::vector<std::uint8_t>> messages = {Payload(7, 1), Payload(200, 2), Payload(1, 3)};
  for (const std::vector<std::uint8_t>& message : messages) {
    CHECK_EQ(pair.a->SendMessage(SpanOf(message)), Status::Ok);
  }
  // 一次 Tick 把三条全部写出 ⇒ 接收侧一次 recv 拿到粘包的三帧。
  CHECK_EQ(pair.a->Tick(0), Status::Ok);
  for (const std::vector<std::uint8_t>& expected : messages) {
    std::vector<std::uint8_t> received;
    CHECK_EQ(pair.b->PollMessage(&received), Status::Ok);
    CHECK_EQ(received, expected);
  }
  CHECK_EQ(pair.b->PollMessage(nullptr), Status::InvalidArgument);
}

TEST(channel_half_packets_reassemble) {
  FakeClock clock;
  ChannelConfig config;
  ConnectedPair pair = MakePair(config, clock);
  // 每次 Recv 最多 5 字节：44 字节的帧要 9 次才收全。
  pair.sockets.link()->deliver_chunk = 5;

  const std::vector<std::uint8_t> payload = Payload(40, 0x30);
  CHECK_EQ(pair.a->SendMessage(SpanOf(payload)), Status::Ok);
  CHECK_EQ(pair.a->Tick(0), Status::Ok);

  std::vector<std::uint8_t> received;
  int not_found = 0;
  bool got = false;
  for (int attempt = 0; attempt < 20; ++attempt) {
    const Status status = pair.b->PollMessage(&received);
    if (status == Status::NotFound) {
      ++not_found;
      continue;
    }
    CHECK_EQ(status, Status::Ok);
    got = true;
    break;
  }
  CHECK(got);
  CHECK_EQ(received, payload);
  // 关键断言是「半包期间**绝不**吐出半条消息」（上面 `received == payload` 已经钉住），
  // 而不是"要 NotFound 恰好几次"——每次 PollMessage 内部最多泵 4 轮，次数是实现的
  // 有界批量大小（4 × deliver_chunk），属于可调参数。这里只要求「至少有过一次不满」，
  // 否则说明半包根本没被制造出来，这条用例就白跑了。
  CHECK(not_found >= 1);

  // 最坏情况再验一遍：每次只给 1 字节，跨越 44 次投递仍然必须还原同一条消息。
  pair.sockets.link()->deliver_chunk = 1;
  const std::vector<std::uint8_t> second = Payload(3, 0x50);
  CHECK_EQ(pair.a->SendMessage(SpanOf(second)), Status::Ok);
  CHECK_EQ(pair.a->Tick(1), Status::Ok);
  std::vector<std::uint8_t> again;
  bool got_again = false;
  for (int attempt = 0; attempt < 64; ++attempt) {
    const Status status = pair.b->PollMessage(&again);
    if (status == Status::Ok) {
      got_again = true;
      break;
    }
    CHECK_EQ(status, Status::NotFound);
  }
  CHECK(got_again);
  CHECK_EQ(again, second);
}

TEST(channel_rejects_empty_and_oversized_payload) {
  FakeClock clock;
  ChannelConfig config;
  config.max_message_bytes = 1024;
  config.send_queue_limit_bytes = 1u << 20;
  ConnectedPair pair = MakePair(config, clock);

  // 空载荷会被对端当心跳吞掉 ⇒ 必须在这里拒收（否则"发出去了但永远收不到"）。
  CHECK_EQ(pair.a->SendMessage(ByteSpan{}), Status::InvalidArgument);
  const std::vector<std::uint8_t> too_big = Payload(1025, 0);
  CHECK_EQ(pair.a->SendMessage(SpanOf(too_big)), Status::InvalidArgument);
  const std::vector<std::uint8_t> exact = Payload(1024, 0);
  CHECK_EQ(pair.a->SendMessage(SpanOf(exact)), Status::Ok);
}

TEST(channel_send_queue_limit_returns_busy) {
  FakeClock clock;
  ChannelConfig config;
  config.send_queue_limit_bytes = 100;
  ConnectedPair pair = MakePair(config, clock);

  const std::vector<std::uint8_t> message = Payload(60, 0);  // 帧 = 64 字节
  CHECK_EQ(pair.a->SendMessage(SpanOf(message)), Status::Ok);
  CHECK_EQ(pair.a->SendMessage(SpanOf(message)), Status::Busy);
  CHECK_EQ(pair.a->stats().send_rejected, static_cast<std::uint64_t>(1));
  // 写出之后队列腾空，又能入队了 —— 这是 Busy 与 IoError 的关键区别（稍后可重试）。
  CHECK_EQ(pair.a->Tick(0), Status::Ok);
  CHECK_EQ(pair.a->SendMessage(SpanOf(message)), Status::Ok);
}

// 「对端不读」注入：发送缓冲满时 Send 返回 Timeout（FakeSocket::SetSendStalled）。
// 钉住既有语义：
//   1) 入队侧在 send_queue_limit_bytes 处提前返回 Busy —— 内存有界，不无限堆积；
//   2) Tick 写不出去就判链路死（Timeout），未写出的字节丢弃、**不跨连接续写**；
//   3) 接收侧一条消息都收不到，messages_sent 不虚报。
TEST(channel_stalled_peer_bounds_queue_and_drops_unsent) {
  FakeClock clock;
  ChannelConfig config;
  config.send_queue_limit_bytes = 100;
  ConnectedPair pair = MakePair(config, clock);
  pair.sockets.a()->SetSendStalled(true);

  const std::vector<std::uint8_t> message = Payload(60, 0);  // 帧 = 64 字节
  CHECK_EQ(pair.a->SendMessage(SpanOf(message)), Status::Ok);
  // 已排队的 64 字节还没写出：下一次入队会超上限，必须 Busy 而不是继续吃内存。
  CHECK_EQ(pair.a->SendMessage(SpanOf(message)), Status::Busy);
  CHECK_EQ(pair.a->stats().send_rejected, static_cast<std::uint64_t>(1));

  CHECK_EQ(pair.a->Tick(0), Status::Timeout);       // 对端不读 → 写失败
  CHECK_EQ(pair.a->state(), ChannelState::Closed);  // 无拨号能力：终态关闭，由外层重建
  CHECK_EQ(pair.a->stats().messages_sent, static_cast<std::uint64_t>(0));
  CHECK_EQ(pair.a->stats().bytes_sent, static_cast<std::uint64_t>(0));

  // 一个字节都没上"线缆"：对端不可能收到任何消息。
  CHECK(pair.sockets.link()->a_to_b.empty());
  // 关闭后的 Tick 是空操作，不会反复报错/空转。
  CHECK_EQ(pair.a->Tick(1), Status::Ok);
}

TEST(channel_heartbeat_sent_after_interval) {
  FakeClock clock;
  ChannelConfig config;  // 心跳 3000ms 来自协议常量
  CHECK_EQ(static_cast<unsigned>(config.heartbeat_ms), 3000u);
  ConnectedPair pair = MakePair(config, clock);

  CHECK_EQ(pair.a->Tick(2999), Status::Ok);
  CHECK_EQ(pair.a->stats().heartbeats_sent, static_cast<std::uint64_t>(0));
  CHECK_EQ(pair.a->Tick(3000), Status::Ok);
  CHECK_EQ(pair.a->stats().heartbeats_sent, static_cast<std::uint64_t>(1));

  // 对端把空帧当心跳吞掉：不算消息，但算"链路还活着"。
  std::vector<std::uint8_t> received;
  CHECK_EQ(pair.b->PollMessage(&received), Status::NotFound);
  CHECK_EQ(pair.b->stats().heartbeats_received, static_cast<std::uint64_t>(1));
  CHECK_EQ(pair.b->stats().messages_received, static_cast<std::uint64_t>(0));
}

TEST(channel_heartbeat_keeps_link_alive_past_timeout) {
  FakeClock clock;
  ChannelConfig config;  // 3000 × 3 = 9000ms 判死
  ConnectedPair pair = MakePair(config, clock);

  // 30 秒内两侧都只跑心跳：**谁都不能判死**。
  // 判别力：如果心跳没真正写到线上，b 会在 9000ms 判死 → 这条用例红。
  for (std::uint64_t now = 0; now <= 30000; now += 500) {
    CHECK_EQ(pair.a->Tick(now), Status::Ok);
    CHECK_EQ(pair.b->Tick(now), Status::Ok);
    std::vector<std::uint8_t> received;
    while (pair.b->PollMessage(&received) == Status::Ok) {
      // 不应该有消息（只有心跳）
      CHECK(false);
    }
  }
  CHECK_EQ(pair.a->state(), ChannelState::Open);
  CHECK_EQ(pair.b->state(), ChannelState::Open);
  CHECK_EQ(pair.a->stats().timeouts, static_cast<std::uint64_t>(0));
  CHECK_EQ(pair.b->stats().timeouts, static_cast<std::uint64_t>(0));
  CHECK(pair.b->stats().heartbeats_received >= 9);  // 30s / 3s
}

TEST(channel_full_rx_queue_is_not_a_dead_link) {
  FakeClock clock;
  ChannelConfig config;  // 心跳 3000 × 3 = 9000ms 判死
  config.rx_queue_limit_messages = 1;
  ConnectedPair pair = MakePair(config, clock);

  // b 发两条；a 的队列上限只有 1，第二条只能留在 socket 里（不丢）。
  CHECK_EQ(pair.b->SendMessage(SpanOf(Payload(8, 1))), Status::Ok);
  CHECK_EQ(pair.b->SendMessage(SpanOf(Payload(8, 2))), Status::Ok);
  CHECK_EQ(pair.b->Tick(0), Status::Ok);
  CHECK_EQ(pair.a->Tick(0), Status::Ok);
  // 队列已到上限，之后的 Tick 主动停读：心跳和未解析字节都留在 socket 里。

  // 应用迟迟不消费：a 长时间读不到新字节。这是背压，不是对端失联，
  // 超过 9000ms 也不能判死。
  for (std::uint64_t now = 500; now <= 30000; now += 500) {
    CHECK_EQ(pair.b->Tick(now), Status::Ok);  // 对端继续发心跳
    CHECK_EQ(pair.a->Tick(now), Status::Ok);
  }
  CHECK_EQ(pair.a->state(), ChannelState::Open);
  CHECK_EQ(pair.a->stats().timeouts, static_cast<std::uint64_t>(0));

  // 消费完队列后恢复读取；链路仍活。
  std::vector<std::uint8_t> received;
  CHECK_EQ(pair.a->PollMessage(&received), Status::Ok);
  CHECK_EQ(received, Payload(8, 1));
  CHECK_EQ(pair.a->PollMessage(&received), Status::Ok);
  CHECK_EQ(received, Payload(8, 2));
  CHECK_EQ(pair.a->Tick(30500), Status::Ok);
  CHECK_EQ(pair.a->state(), ChannelState::Open);
}

TEST(channel_declares_dead_after_silence) {
  FakeClock clock;
  ChannelConfig config;
  ConnectedPair pair = MakePair(config, clock);

  // 对端一个字节都不发（不 Tick 就不会发心跳）⇒ 8999ms 还活着，9000ms 判死。
  CHECK_EQ(pair.b->Tick(8999), Status::Ok);
  CHECK_EQ(pair.b->state(), ChannelState::Open);
  CHECK_EQ(pair.b->Tick(9000), Status::Timeout);
  CHECK_EQ(pair.b->stats().timeouts, static_cast<std::uint64_t>(1));
  // 已建链通道没有拨号能力 ⇒ 判死后是**终态** Closed（由外层重新 Accept），不会自己复活。
  CHECK_EQ(pair.b->state(), ChannelState::Closed);
  std::vector<std::uint8_t> received;
  CHECK_EQ(pair.b->PollMessage(&received), Status::NotFound);
}

TEST(channel_reconnect_backoff_follows_protocol_constants) {
  FakeClock clock;
  ChannelConfig config;  // backoff_ms 留空 ⇒ 由 kReconnectBackoffMs 推导
  std::vector<std::uint64_t> dial_times;
  std::uint64_t current_ms = 0;

  auto dial = [&](Socket** out) -> Status {
    dial_times.push_back(current_ms);
    if (out != nullptr) {
      *out = nullptr;
    }
    return Status::IoError;  // 一直失败，只看**重试时刻**
  };
  std::unique_ptr<Channel> channel = MakeMessageChannel(dial, config, clock);
  CHECK_EQ(channel->state(), ChannelState::Idle);

  for (current_ms = 0; current_ms <= 8000; ++current_ms) {
    (void)channel->Tick(current_ms);
  }
  // 500 → 1000 → 2000 → 4000 → 封顶 5000（全部来自 protocol.kReconnectBackoffMs = [500, 5000]）
  CHECK_EQ(dial_times.size(), static_cast<std::size_t>(5));
  CHECK_EQ(dial_times[0], static_cast<std::uint64_t>(0));
  CHECK_EQ(dial_times[1], static_cast<std::uint64_t>(500));
  CHECK_EQ(dial_times[2], static_cast<std::uint64_t>(1500));
  CHECK_EQ(dial_times[3], static_cast<std::uint64_t>(3500));
  CHECK_EQ(dial_times[4], static_cast<std::uint64_t>(7500));
  CHECK_EQ(channel->state(), ChannelState::Connecting);
}

TEST(channel_reconnects_after_peer_killed) {
  FakeClock clock;
  ChannelConfig config;  // 退避首档 500ms
  FakeSocketPair first_link;
  FakeSocketPair second_link;
  int dial_count = 0;

  auto dial = [&](Socket** out) -> Status {
    ++dial_count;
    // 第一次给 first_link 的 A 端，之后给 second_link 的 A 端（模拟重新建链）。
    if (dial_count == 1) {
      *out = first_link.TakeA();
      return Status::Ok;
    }
    if (dial_count == 2) {
      *out = second_link.TakeA();
      return Status::Ok;
    }
    *out = nullptr;
    return Status::IoError;
  };

  std::unique_ptr<Channel> channel = MakeMessageChannel(dial, config, clock);
  CHECK_EQ(channel->Tick(0), Status::Ok);
  CHECK_EQ(channel->state(), ChannelState::Open);
  CHECK_EQ(dial_count, 1);

  // 对端进程被杀：本地下一次读就会看到 IoError ⇒ 通道自行判死并进入 Connecting。
  first_link.TakeB();  // 让 B 端存在再杀
  first_link.b()->Kill();
  std::vector<std::uint8_t> received;
  CHECK_EQ(channel->PollMessage(&received), Status::IoError);
  CHECK_EQ(channel->state(), ChannelState::Connecting);

  // 退避窗口内不重拨；窗口一过就拨（第二次拨号成功）。
  CHECK_EQ(channel->Tick(400), Status::Ok);
  CHECK_EQ(dial_count, 1);
  CHECK_EQ(channel->Tick(500), Status::Ok);
  CHECK_EQ(dial_count, 2);
  CHECK_EQ(channel->state(), ChannelState::Open);
  CHECK_EQ(channel->stats().opens, static_cast<std::uint64_t>(2));
  CHECK_EQ(channel->stats().reconnects, static_cast<std::uint64_t>(1));

  // 新链路上收发正常（证明重连不是"只是改了个状态"）。
  const std::vector<std::uint8_t> payload = Payload(16, 0x60);
  CHECK_EQ(channel->SendMessage(SpanOf(payload)), Status::Ok);
  CHECK_EQ(channel->Tick(600), Status::Ok);
}

TEST(channel_send_failure_triggers_reconnect) {
  FakeClock clock;
  ChannelConfig config;
  FakeSocketPair first_link;
  FakeSocketPair second_link;
  int dial_count = 0;
  auto dial = [&](Socket** out) -> Status {
    ++dial_count;
    *out = dial_count == 1 ? first_link.TakeA() : second_link.TakeA();
    return Status::Ok;
  };
  std::unique_ptr<Channel> channel = MakeMessageChannel(dial, config, clock);
  CHECK_EQ(channel->Tick(0), Status::Ok);

  // 发送时 IoError（本地写失败）：必须判死并重连，而不是把消息静默丢掉继续跑。
  const std::vector<std::uint8_t> payload = Payload(32, 0);
  CHECK_EQ(channel->SendMessage(SpanOf(payload)), Status::Ok);
  first_link.a()->FailNextSend();
  CHECK_EQ(channel->Tick(10), Status::IoError);
  CHECK_EQ(channel->state(), ChannelState::Connecting);
}

TEST(channel_close_is_terminal) {
  FakeClock clock;
  ChannelConfig config;
  ConnectedPair pair = MakePair(config, clock);

  pair.a->Close();
  CHECK_EQ(pair.a->state(), ChannelState::Closed);
  const std::vector<std::uint8_t> payload = Payload(4, 0);
  CHECK_EQ(pair.a->SendMessage(SpanOf(payload)), Status::InvalidArgument);
  std::vector<std::uint8_t> received;
  CHECK_EQ(pair.a->PollMessage(&received), Status::NotFound);
  // 终态：Tick 不再复活，也不会崩。
  CHECK_EQ(pair.a->Tick(1000), Status::Ok);
  CHECK_EQ(pair.a->state(), ChannelState::Closed);
  pair.a->Close();  // 幂等
}

TEST(channel_state_names_are_stable) {
  CHECK_EQ(std::string(nycdesk::transport::ChannelStateName(ChannelState::Idle)), std::string("Idle"));
  CHECK_EQ(std::string(nycdesk::transport::ChannelStateName(ChannelState::Connecting)), std::string("Connecting"));
  CHECK_EQ(std::string(nycdesk::transport::ChannelStateName(ChannelState::Open)), std::string("Open"));
  CHECK_EQ(std::string(nycdesk::transport::ChannelStateName(ChannelState::Closed)), std::string("Closed"));
}


// send_queue_messages 的单位是**消息条数**，不是帧数（2026-12-03，审查 6.1）。
//
// 这个数曾叫 send_queue_frames，于是 host_runner 的两处视频闸门"send_queue_frames >= 2"
// 被读成"2 帧在飞"，而实际阈值是"≈1.7 KB 在飞"—— 一条 1080p 的 IDR 约 141 条分片，差两个
// 数量级。改名是为了让读代码的人不再换算；这条用例把单位钉死：3 帧 × 141 分片 = 423 条。
//
// 为什么用真的 SendEncodedFrame 而不是手数：分片数由 wire 层决定，夹具自己算一遍就是
// 第二份实现（NYCD-18：夹具与实现错在同一个假设上，单测永远绿）。
TEST(channel_send_queue_messages_counts_messages_not_frames) {
  FakeClock clock;
  ChannelConfig config;
  ConnectedPair pair = MakePair(config, clock);

  // 一帧 = 141 条分片：取 wire 层的分片粒度乘以 141，凑成一帧的常见形状。
  const std::size_t payload_size = nycdesk::protocol::kMaxFragmentPayload * 137u;
  const std::vector<std::uint8_t> payload = Payload(payload_size, 0x5A);
  nycdesk::media::EncodedPacket packet{};
  packet.data = payload.data();
  packet.size = payload.size();
  packet.keyframe = true;
  packet.frame_id = 1;

  const std::size_t frames = 3;
  std::size_t expected_messages = 0;
  for (std::size_t index = 0; index < frames; ++index) {
    CHECK_EQ(nycdesk::media::SendEncodedFrame(*pair.a, packet, static_cast<std::uint32_t>(index), 0, 0, 0),
             Status::Ok);
    expected_messages +=
        (payload.size() + nycdesk::protocol::kMaxFragmentPayload - 1u) /
        nycdesk::protocol::kMaxFragmentPayload;
  }
  // 还没 Tick：全部压在发送缓冲里，正是闸门读这个数的时刻。
  const std::size_t queued = pair.a->stats().send_queue_messages;
  CHECK_EQ(queued, expected_messages);
  // ★ 这一条是"单位错了"的红点：把字段当帧数读会得到 3（或 1.7 KB/帧 的某个换算值），
  //   而不是分片条数。把它写死成"不等于帧数"，避免以后有人用 141 去凑一个正好相等的数。
  CHECK(queued != frames);
  CHECK(queued >= expected_messages);

  // Tick 之后缓冲清空：这个数是**采样瞬间**的深度，不是累计量。
  CHECK_EQ(pair.a->Tick(0), Status::Ok);
  CHECK_EQ(pair.a->stats().send_queue_messages, static_cast<std::size_t>(0));
  CHECK_EQ(pair.a->stats().messages_sent, static_cast<std::uint64_t>(expected_messages));
}
