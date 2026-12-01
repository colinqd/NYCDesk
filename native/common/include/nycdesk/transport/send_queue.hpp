// 分级发送队列：把「一条 TCP 流」上的三类消息按优先级排序，并给文件块设让路粒度。
//
// 背景（docs/session-channels.md §2.2）：TCP 只有一条有序字节流，队头阻塞是结构性的。
// 输入一条 60–160 B，晚 100 ms 用户就"点不准"；文件块 64 KB，晚 100 ms 没人看得出来。
// 因此发送顺序必须是 Input.reliable > File > Video，而不是谁先产生谁先写。
//
// 这一层**只管排队与顺序**：心跳、重连、framing 都在 transport::Channel 里。队列把消息交给
// Channel::SendMessage 之后，字节就进了通道的发送缓冲，所以「输入不排在几百 KB 文件后面」
// 的落地方式是**限制通道缓冲里文件/视频的字节数**（channel_queue_limit_bytes），而不是
// 指望 TCP 讲道理。
//
// 线程模型：单线程（会话循环）。Send/Pump/DropQueued 只能由同一个所有者线程调用；
// 跨线程入队的入口是各 runner 自己的输入队列（InputInjector），不是这里。

#ifndef NYCDESK_TRANSPORT_SEND_QUEUE_HPP_
#define NYCDESK_TRANSPORT_SEND_QUEUE_HPP_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string_view>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/channel.hpp"

namespace nycdesk {
namespace transport {

// 数字越小越优先。顺序是产品口径：输入可靠性 > 文件 > 视频。
enum class SendClass : std::uint8_t {
  Reliable = 0,
  File = 1,
  Video = 2,
};

const char* SendClassName(SendClass cls) noexcept;

// 已编码消息的发送口。文件传输核心只认识这个接口（不认识 Channel、不认识 TCP），
// 单测因此可以拿一个收集器把消息解回来验字段。
class MessageSink {
 public:
  virtual ~MessageSink() = default;
  virtual Status Send(SendClass cls, ByteSpan payload) = 0;
};

struct SendQueueConfig {
  // ★ 每轮最多连续发几个文件块。默认 8 块 × 64 KB = 512 KB。
  //
  // 为什么是 8：一轮之后必须给视频一次机会，否则 30 fps 下画面会成段停住（"文件在传、
  // 画面不动"）；而每块都是一次 87 KB 的 JSON+base64 编码与一次 64 KB 读盘，8 块正好是
  // 一帧编码耗时的量级——再大就会把视频帧的抖动拉长，再小则编码/系统调用开销占比变高。
  // 这个值同时是「输入最多排在一轮文件块后面」的上界：Reliable 每轮都插在最前面。
  std::size_t file_burst_chunks{8};
  // 单个文件块的标称字节数（只用于把块折成字节预算与日志；真正的切片在 file_transfer）。
  std::size_t file_chunk_bytes{64u * 1024u};
  // 一次 Pump 最多写多少字节：调用方在热循环里每拍调一次，这里必须有界。
  std::size_t max_bytes_per_pump{2u * 1024u * 1024u};
  // Channel 发送缓冲里允许积压的字节。超过它就不再入队 File/Video（Reliable 永远放行）。
  std::size_t channel_queue_limit_bytes{256u * 1024u};
  // 各类队列自身的容量上限（字节）。Reliable 不用这个上限：可靠消息丢了就是功能缺陷，
  // 宁可让 Send 返回 Busy 让调用方重试，也不要静默丢弃。
  std::size_t max_file_queue_bytes{8u * 1024u * 1024u};
  std::size_t max_video_queue_bytes{4u * 1024u * 1024u};
  // 延迟采样窗口：每发出一条记一条 enqueue→send 的微秒数，用于报 P50/P95。
  std::size_t delay_samples{4096};
};

struct SendClassStats {
  std::uint64_t messages_enqueued{0};
  std::uint64_t messages_sent{0};
  std::uint64_t bytes_enqueued{0};
  std::uint64_t bytes_sent{0};
  std::size_t queued_messages{0};
  std::size_t queued_bytes{0};
  // 排队延迟（入队 → 交给 Channel）的百分位，微秒。空队列时全为 0。
  std::uint64_t delay_p50_us{0};
  std::uint64_t delay_p95_us{0};
  std::uint64_t delay_max_us{0};
};

struct SendQueueStats {
  SendClassStats reliable;
  SendClassStats file;
  SendClassStats video;
  std::uint64_t pumps{0};
  std::uint64_t rounds{0};
  // Channel 缓冲已满导致 File/Video 这一轮没发出去（不是错误，下一拍会继续）。
  std::uint64_t deferred_for_backpressure{0};
  // 分类队列满导致 Enqueue 返回 Busy 的次数。
  std::uint64_t enqueue_rejected{0};
};

class SendQueue final : public MessageSink {
 public:
  SendQueue(Channel& channel, Clock& clock, SendQueueConfig config = {});

  SendQueue(const SendQueue&) = delete;
  SendQueue& operator=(const SendQueue&) = delete;

  // 入队（拷贝载荷）。返回 Busy = 该分类队列满；InvalidArgument = 载荷为空/超限/通道已关。
  Status Send(SendClass cls, ByteSpan payload) override;

  // 按优先级把消息交给 Channel。每拍（session.Pump 之后）调一次。
  // 返回 Ok 表示"这一拍没有致命错误"；通道已关时返回其状态，且队列被清空。
  Status Pump();

  // 丢弃某一类尚未发出的消息（取消文件传输时用）。已交给 Channel 的字节无法撤回。
  void DropQueued(SendClass cls);

  const SendQueueStats& stats() const noexcept;

 private:
  struct Queued {
    std::vector<std::uint8_t> payload;
    std::uint64_t enqueued_us{0};
  };
  struct Lane {
    std::deque<Queued> queue;
    SendClassStats stats;
    std::deque<std::uint64_t> delays;
    std::size_t queued_bytes{0};
  };

  Lane& LaneFor(SendClass cls) noexcept;
  const Lane& LaneFor(SendClass cls) const noexcept;
  bool ChannelBackedUp() const;
  Status SendFront(Lane& lane, SendClass cls);
  void RecordDelay(Lane& lane, std::uint64_t delay_us);
  void RecomputeDelayStats(Lane& lane) const;

  Channel& channel_;
  Clock& clock_;
  SendQueueConfig config_;
  Lane reliable_;
  Lane file_;
  Lane video_;
  mutable SendQueueStats stats_;
};

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_SEND_QUEUE_HPP_
