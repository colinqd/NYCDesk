// 分级发送队列单测：顺序（Reliable > File > Video）、每轮让路粒度、背压、延迟统计。
//
// 用假 Channel 记录 SendMessage 的调用顺序：这正是不挡输入的性质本身——输入插在文件块
// 前面，而不是等一整批文件写完。全部 FakeClock，不 sleep。

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/transport/send_queue.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::FakeClock;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::transport::Channel;
using nycdesk::transport::ChannelConfig;
using nycdesk::transport::ChannelState;
using nycdesk::transport::ChannelStats;
using nycdesk::transport::SendClass;
using nycdesk::transport::SendQueue;
using nycdesk::transport::SendQueueConfig;

// 只记录"交给了通道什么、顺序如何"的假通道。queue_bytes 模拟通道发送缓冲的积压。
class RecordingChannel final : public Channel {
 public:
  Status SendMessage(ByteSpan payload) override {
    sent.emplace_back(reinterpret_cast<const char*>(payload.data), payload.size);
    return Status::Ok;
  }
  Status PollMessage(std::vector<std::uint8_t>*) override { return Status::NotFound; }
  Status Tick(std::uint64_t) override { return Status::Ok; }
  ChannelState state() const override { return ChannelState::Open; }
  ChannelStats stats() const override {
    ChannelStats snapshot;
    snapshot.send_queue_bytes = queue_bytes;
    return snapshot;
  }
  void Close() override {}

  std::vector<std::string> sent;
  std::size_t queue_bytes{0};
};

Status SendText(SendQueue& queue, SendClass cls, const std::string& text) {
  return queue.Send(cls, MakeSpan(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

}  // namespace

TEST(send_queue_priority_order_and_burst) {
  RecordingChannel channel;
  FakeClock clock;
  SendQueueConfig config;
  SendQueue queue(channel, clock, config);

  // 先塞视频与文件，最后塞一条可靠消息：可靠消息必须排到最前面（不挡输入）。
  CHECK_EQ(SendText(queue, SendClass::Video, "V"), Status::Ok);
  for (int index = 0; index < 20; ++index) {
    CHECK_EQ(SendText(queue, SendClass::File, "F" + std::to_string(index)), Status::Ok);
  }
  CHECK_EQ(SendText(queue, SendClass::Reliable, "R"), Status::Ok);
  CHECK_EQ(queue.Pump(), Status::Ok);

  // 期望：R，然后 8 个文件块，然后一次视频让路；视频发完后只剩文件。
  std::vector<std::string> expected;
  expected.push_back("R");
  for (int index = 0; index < 8; ++index) {
    expected.push_back("F" + std::to_string(index));
  }
  expected.push_back("V");
  for (int index = 8; index < 20; ++index) {
    expected.push_back("F" + std::to_string(index));
  }
  CHECK_EQ(channel.sent.size(), expected.size());
  if (channel.sent.size() == expected.size()) {
    for (std::size_t index = 0; index < expected.size(); ++index) {
      CHECK_EQ(channel.sent[index], expected[index]);
    }
  }
  const nycdesk::transport::SendQueueStats stats = queue.stats();
  CHECK_EQ(stats.file.messages_sent, static_cast<std::uint64_t>(20));
  CHECK_EQ(stats.reliable.messages_sent, static_cast<std::uint64_t>(1));
  CHECK_EQ(stats.video.messages_sent, static_cast<std::uint64_t>(1));
}

TEST(send_queue_backpressure_defers_file_and_video) {
  RecordingChannel channel;
  FakeClock clock;
  SendQueueConfig config;
  // 让路判据是「通道积压 >= allowance」，而速率未知时 allowance 取探测值
  // （channel_queue_min_bytes）——所以夹具要压的是探测值，不是通道硬上限。
  config.channel_queue_min_bytes = 1024;
  config.channel_queue_limit_bytes = 1024;
  SendQueue queue(channel, clock, config);

  channel.queue_bytes = 2048;  // 通道已积压：只允许可靠消息进队/发出
  CHECK_EQ(SendText(queue, SendClass::File, "F0"), Status::Ok);
  CHECK_EQ(SendText(queue, SendClass::Video, "V0"), Status::Ok);
  CHECK_EQ(SendText(queue, SendClass::Reliable, "R0"), Status::Ok);
  CHECK_EQ(queue.Pump(), Status::Ok);
  CHECK_EQ(channel.sent.size(), static_cast<std::size_t>(1));
  CHECK_EQ(channel.sent[0], std::string("R0"));
  CHECK_EQ(queue.stats().file.queued_messages, static_cast<std::size_t>(1));
  CHECK_EQ(queue.stats().video.queued_messages, static_cast<std::size_t>(1));

  // 通道腾空后同一批消息继续走，不丢。
  channel.queue_bytes = 0;
  CHECK_EQ(queue.Pump(), Status::Ok);
  CHECK_EQ(channel.sent.size(), static_cast<std::size_t>(3));
  CHECK_EQ(channel.sent[1], std::string("F0"));
  CHECK_EQ(channel.sent[2], std::string("V0"));
}

TEST(send_queue_queue_delay_percentiles) {
  RecordingChannel channel;
  FakeClock clock;
  SendQueueConfig config;
  SendQueue queue(channel, clock, config);

  // 可靠消息在 0 时刻入队，1000us 后才发；文件块 5000us 后发。
  CHECK_EQ(SendText(queue, SendClass::Reliable, "R"), Status::Ok);
  CHECK_EQ(SendText(queue, SendClass::File, "F"), Status::Ok);
  clock.AdvanceUs(1000);
  CHECK_EQ(queue.Pump(), Status::Ok);
  CHECK_EQ(queue.stats().reliable.delay_p50_us, static_cast<std::uint64_t>(1000));
  CHECK_EQ(queue.stats().reliable.delay_p95_us, static_cast<std::uint64_t>(1000));
  // 同一拍里文件块是在可靠消息之后发出的，延迟也是 1000us（不是 0）。
  CHECK_EQ(queue.stats().file.delay_p95_us, static_cast<std::uint64_t>(1000));

  // 再入队一条，等 4000us 才发：样本变成 {1000, 4000}，最近秩法 P95 = 4000。
  CHECK_EQ(SendText(queue, SendClass::Reliable, "R2"), Status::Ok);
  clock.AdvanceUs(4000);
  CHECK_EQ(queue.Pump(), Status::Ok);
  CHECK_EQ(queue.stats().reliable.delay_p50_us, static_cast<std::uint64_t>(1000));
  CHECK_EQ(queue.stats().reliable.delay_p95_us, static_cast<std::uint64_t>(4000));
  CHECK_EQ(queue.stats().reliable.delay_max_us, static_cast<std::uint64_t>(4000));
}

TEST(send_queue_drop_class) {
  RecordingChannel channel;
  FakeClock clock;
  SendQueue queue(channel, clock, SendQueueConfig{});
  for (int index = 0; index < 4; ++index) {
    CHECK_EQ(SendText(queue, SendClass::File, "F" + std::to_string(index)), Status::Ok);
  }
  queue.DropQueued(SendClass::File);
  CHECK_EQ(queue.Pump(), Status::Ok);
  CHECK_EQ(channel.sent.size(), static_cast<std::size_t>(0));
  CHECK_EQ(queue.stats().file.queued_messages, static_cast<std::size_t>(0));
}
