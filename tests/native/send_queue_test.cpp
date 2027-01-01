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
    if (buffer_sends) {
      queue_bytes += payload.size;
    }
    return Status::Ok;
  }
  Status SendSensitiveMessage(ByteSpan payload) override { return SendMessage(payload); }
  Status PollMessage(std::vector<std::uint8_t>*) override { return Status::NotFound; }
  Status Tick(std::uint64_t) override { return Status::Ok; }
  ChannelState state() const override { return ChannelState::Open; }
  ChannelStats stats() const override {
    ChannelStats snapshot;
    snapshot.send_queue_bytes = queue_bytes;
    snapshot.bytes_sent = bytes_sent;
    return snapshot;
  }
  void Close() override {}

  std::vector<std::string> sent;
  std::size_t queue_bytes{0};
  std::uint64_t bytes_sent{0};
  // true 时把交给通道的消息记进发送缓冲（模拟非阻塞 Channel 的 tx_buf 真会涨），
  // 让 SendQueue 在 Pump 内撞上真实的 ChannelBackedUp 并累计 deferred_for_backpressure。
  bool buffer_sends{false};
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

// 音频自己的道（schema_rev 24，NYCD-154）：排在 Reliable 之后、File 之前。
//
// 为什么这一条必须单独钉：需求是「音频不得被视频与文件阻塞」。文件块一轮 8 块共 512 KB，
// 在 24 KB/s 的链路上就是二十几秒 —— 音频排在文件后面等于一段时间完全没声音。
// 同时它也不能越过 Reliable：输入一条几十字节，晚 100ms 用户就点不准。
TEST(send_queue_audio_lane_precedes_file_and_video) {
  RecordingChannel channel;
  FakeClock clock;
  SendQueueConfig config;
  SendQueue queue(channel, clock, config);

  CHECK_EQ(SendText(queue, SendClass::Video, "V"), Status::Ok);
  for (int index = 0; index < 4; ++index) {
    CHECK_EQ(SendText(queue, SendClass::File, "F" + std::to_string(index)), Status::Ok);
  }
  CHECK_EQ(SendText(queue, SendClass::Audio, "A0"), Status::Ok);
  CHECK_EQ(SendText(queue, SendClass::Audio, "A1"), Status::Ok);
  CHECK_EQ(SendText(queue, SendClass::Reliable, "R"), Status::Ok);
  CHECK_EQ(queue.Pump(), Status::Ok);

  // 期望：R（输入永远第一）→ A0,A1（音频整轮发完，不受 file_burst 限制）→ 文件块 → 视频。
  std::vector<std::string> expected{"R", "A0", "A1"};
  for (int index = 0; index < 4; ++index) {
    expected.push_back("F" + std::to_string(index));
  }
  expected.push_back("V");
  CHECK_EQ(channel.sent.size(), expected.size());
  if (channel.sent.size() == expected.size()) {
    for (std::size_t index = 0; index < expected.size(); ++index) {
      CHECK_EQ(channel.sent[index], expected[index]);
    }
  }
  const nycdesk::transport::SendQueueStats stats = queue.stats();
  CHECK_EQ(stats.audio.messages_sent, static_cast<std::uint64_t>(2));
  CHECK_EQ(stats.audio.bytes_sent, static_cast<std::uint64_t>(4));
}

// 音频的容量上限是**安全阀**（256 KB ≈ 32 秒），不是「能排多久」：满了要返回 Busy
// 让调用方丢帧，而不是无声地把队列撑到几 MB、恢复后一股脑涌出 30 秒前的语音。
TEST(send_queue_audio_queue_cap_returns_busy) {
  RecordingChannel channel;
  FakeClock clock;
  SendQueueConfig config;
  // 通道积压使它不能发出去：音频积在队列里才能碰到上限。
  channel.queue_bytes = config.channel_queue_limit_bytes;
  SendQueue queue(channel, clock, config);

  std::string blob(config.max_audio_queue_bytes / 2u + 1u, 'a');
  CHECK_EQ(SendText(queue, SendClass::Audio, blob), Status::Ok);
  CHECK_EQ(SendText(queue, SendClass::Audio, blob), Status::Busy);
  // 别的道不受影响：音频满了不许把视频一起挡掉。
  CHECK_EQ(SendText(queue, SendClass::Video, "V"), Status::Ok);
}

// 摄像头是**第三条视频流**（stream_id=1），2026-12-09 真机上「摄像头已打开、0 帧」的根因
// 就是它与桌面共用 Video 道：桌面那一路的积压让摄像头帧在 SendFront 上撞 Busy、在
// pump_camera 里被当积压丢掉。这条用例钉住两件事，两件都是需求本身：
//   1. 摄像头排在自己的道上、排在 File 与 Video **之前**（桌面积压不影响它出队）；
//   2. 通道背压时摄像头仍有「保底一条」——不是整段跳过，那是 0 帧的另一条入口。
// 同时钉住记账分道：stats.camera 与 stats.video 各自计数，合起来就再也说不清谁挨饿了。
TEST(send_queue_camera_lane_priority_and_floor) {
  RecordingChannel channel;
  FakeClock clock;
  SendQueueConfig config;
  SendQueue queue(channel, clock, config);

  CHECK_EQ(SendText(queue, SendClass::Video, "V"), Status::Ok);
  for (int index = 0; index < 4; ++index) {
    CHECK_EQ(SendText(queue, SendClass::File, "F" + std::to_string(index)), Status::Ok);
  }
  for (int index = 0; index < 3; ++index) {
    CHECK_EQ(SendText(queue, SendClass::Camera, "C" + std::to_string(index)), Status::Ok);
  }
  CHECK_EQ(SendText(queue, SendClass::Reliable, "R"), Status::Ok);
  CHECK_EQ(queue.Pump(), Status::Ok);

  // 期望：R → C0..C2（一轮发完 3 条，burst 上限 8）→ 文件块 → 视频。
  std::vector<std::string> expected{"R", "C0", "C1", "C2"};
  for (int index = 0; index < 4; ++index) {
    expected.push_back("F" + std::to_string(index));
  }
  expected.push_back("V");
  CHECK_EQ(channel.sent.size(), expected.size());
  if (channel.sent.size() == expected.size()) {
    for (std::size_t index = 0; index < expected.size(); ++index) {
      CHECK_EQ(channel.sent[index], expected[index]);
    }
  }
  CHECK_EQ(queue.stats().camera.messages_sent, static_cast<std::uint64_t>(3));
  CHECK_EQ(queue.stats().video.messages_sent, static_cast<std::uint64_t>(1));

  // 背压：摄像头仍要放行一条，文件与视频整段让路（顺序与「有没有出帧」无关）。
  channel.sent.clear();
  channel.queue_bytes = config.channel_queue_limit_bytes;
  CHECK_EQ(SendText(queue, SendClass::Camera, "C3"), Status::Ok);
  CHECK_EQ(SendText(queue, SendClass::Camera, "C4"), Status::Ok);
  CHECK_EQ(SendText(queue, SendClass::File, "F9"), Status::Ok);
  CHECK_EQ(queue.Pump(), Status::Ok);
  // 一次 Pump 内连跑多轮，保底只给一次：否则一拍就能把整条摄像头队列灌进顶满的通道。
  CHECK_EQ(channel.sent.size(), static_cast<std::size_t>(1));
  if (channel.sent.size() == 1) {
    CHECK_EQ(channel.sent[0], std::string("C3"));
  }
  // 下一拍照样放行一条：背压下也不会把摄像头挤成 0 帧。
  channel.sent.clear();
  CHECK_EQ(queue.Pump(), Status::Ok);
  CHECK_EQ(channel.sent.size(), static_cast<std::size_t>(1));
  if (channel.sent.size() == 1) {
    CHECK_EQ(channel.sent[0], std::string("C4"));
  }
  CHECK_EQ(queue.stats().file.queued_messages, static_cast<std::size_t>(1));
}

// NYCD-506：速率估计是"链路容量"，不是"内容码率"。
// 静止桌面时内容码率塌到 ~1 KB/s；旧实现把它当链路速率，allowance 掉到 1KB 地板，
// 一颗 303KB 的瞬变 P 帧只能每拍发一片 1200B（100Hz 下 2.5s 才发完），积压判据把
// 它算成 400ms 拥塞 → 自适应 4000→1700 → 预算拒发。新规则：没有通道背压时低样本
// 不降估计；只有连续 >=4 个 250ms 样本通道缓冲非空（真被链路挡住）才向下修正。
TEST(send_queue_rate_estimate_ignores_static_content_until_backlogged) {
  RecordingChannel channel;
  FakeClock clock;
  SendQueueConfig config;
  config.rate_sample_ms = 100;
  config.rate_window_samples = 4;
  config.channel_queue_budget_ms = 50;
  config.channel_queue_min_bytes = 4096;
  config.channel_queue_floor_bytes = 1024;
  SendQueue queue(channel, clock, config);

  // 1) 一段高吞吐：每 100ms 交出 50KB（500KB/s），通道缓冲每次都被 Tick 清空。
  CHECK_EQ(queue.Pump(), Status::Ok);
  for (int index = 0; index < 3; ++index) {
    clock.AdvanceUs(100000);
    channel.bytes_sent += 50000;
    CHECK_EQ(queue.Pump(), Status::Ok);
  }
  CHECK_EQ(queue.link_bytes_per_second(), static_cast<std::uint64_t>(500000));
  CHECK_EQ(queue.inflight_allowance(), static_cast<std::size_t>(25000));

  // 2) 静止桌面：内容码率 ~1KB/s，但通道从没积压 → 估计必须保持 500KB/s，
  //    不能塌到 1KB 预算（否则下一颗大帧被钉成每拍一片）。
  for (int index = 0; index < 8; ++index) {
    clock.AdvanceUs(100000);
    channel.bytes_sent += 100;
    CHECK_EQ(queue.Pump(), Status::Ok);
  }
  CHECK_EQ(queue.link_bytes_per_second(), static_cast<std::uint64_t>(500000));
  CHECK_EQ(queue.inflight_allowance(), static_cast<std::size_t>(25000));
  CHECK(!queue.backpressured());

  // 3) 链路真的变慢：假 Channel 模拟真实非阻塞部分写 —— SendMessage 把消息记进 tx_buf，
  //    每 100ms 的 Tick 只从 tx_buf 写出 2400B（24KB/s），剩下的字节留在 send_queue_bytes
  //    里让采样点看到。窗口里过半样本通道缓冲非空后估计降到 24KB/s（不是人工阻塞时长）。
  channel.queue_bytes = 0;
  channel.buffer_sends = true;
  const std::string video_chunk(2000u, 'v');
  for (int index = 0; index < 4; ++index) {
    clock.AdvanceUs(100000);
    for (int message = 0; message < 14; ++message) {
      CHECK_EQ(SendText(queue, SendClass::Video, video_chunk), Status::Ok);
    }
    CHECK_EQ(queue.Pump(), Status::Ok);
    const std::size_t drained =
        channel.queue_bytes < 2400u ? channel.queue_bytes : static_cast<std::size_t>(2400u);
    channel.queue_bytes -= drained;
    channel.bytes_sent += drained;
  }
  CHECK_EQ(queue.link_bytes_per_second(), static_cast<std::uint64_t>(24000));
  CHECK_EQ(queue.inflight_allowance(), static_cast<std::size_t>(1200));
  CHECK(queue.backpressured());
}
