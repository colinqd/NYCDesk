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
#include <utility>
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
  // 链路速率的当前估计（字节/秒），0 = 还不知道。文件传输用它决定"一块切多大"：
  // 慢链路上一个 64 KB 块本身就要好几秒，输入排在一个块后面就已经不可接受了，
  // 所以块大小必须跟着带宽走，而不是写死 64 KB。
  virtual std::uint64_t link_bytes_per_second() const { return 0; }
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
  // ★ 让路粒度是**时间**，不是字节数。
  //
  // 固定 256 KB 在回环上看不出问题（清空这些字节是毫秒级），但在用户那条 24 KB/s 的链路上
  // 就是十几秒的输入队头延迟 —— 同一份"字节预算"在快慢链路上对应的时间差三个数量级。
  // 所以这里的判据是"信道缓冲里压着的字节 ≈ 多少毫秒的链路时间"，字节数由实测速率折算：
  //   allowance = clamp(rate × channel_queue_budget_ms, min, limit)
  // Reliable（输入）永远放行：它只在 allowance 之外受"物理上一拍只能写这么多"的限制。
  std::uint32_t channel_queue_budget_ms{50};
  // 折算结果的绝对夹子：再快也不许把信道缓冲堆过 limit；再慢也至少给 floor，
  // 否则一条消息都塞不进去，链路会彻底停住。
  std::size_t channel_queue_limit_bytes{256u * 1024u};
  // ★ 速率已知时的下限必须**小到能让时间预算生效**：24 KB/s 的链路上 16 KB 就是
  // 683 ms，比预算大一个数量级，于是"预算 50 ms"在这条链路上名存实亡（实测
  // 就在这个下限上）。1 KiB 取的是"至少塞得进一个最小文件块"。
  std::size_t channel_queue_floor_bytes{1024};
  // 速率还未知时的探测值。它是**起步阶段一次 Pump 能灌进通道的上限**，所以也是慢链路上
  // 起步那几秒的一次性冻结时长：16 KB 在 24 KB/s 上就是 683 ms（实测会话循环第一拍就被
  // 冻住 0.7 s，20 s 窗口里只跑出 66 拍）。4 KB 在 24 KB/s 上是 170 ms，在 8 MiB/s 上
  // 一拍 4 KB 也足够把链路喂满，不会拖慢快链路的收敛。
  std::size_t channel_queue_min_bytes{4u * 1024u};
  // 速率估计的采样周期与窗口长度。★ 不能用"相邻两个样本差"：`bytes_sent` 只在一次
  // `send()` 整块完成时才跳变，慢链路上它一跳就是几十 KB（内核缓冲一次收下），样本差
  // 会被算成 400 KB/s 并把块大小与 allowance 一起抬上去（实测 24 KB/s 的链路上估计到
  // 52 KB/s，块涨到 2.6 KB，一拍阻塞 300 ms）。
  // 改成"最近 2 秒的累计字节 / 2 秒"：窗口跨过多个发送轮次，跳变被平均掉。
  std::uint32_t rate_sample_ms{250};
  std::uint32_t rate_window_samples{8};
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
  // 见 MessageSink::link_bytes_per_second。未知时返回 0。
  std::uint64_t link_bytes_per_second() const override;
  // 按当前速率折算出的"信道缓冲允许积压多少字节"（诊断/测试用）。
  std::size_t inflight_allowance() const;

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

  void UpdateRateEstimate(std::uint64_t now_us);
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
  // 链路速率估计（EMA，字节/秒）。样本来自 Channel::stats().bytes_sent 的差分 ——
  // 那是唯一同时包含三条通道真实出流量的事实来源。
  std::uint64_t rate_bytes_per_second_{0};
  // (采样时刻, 通道已交出字节数) 的滑动窗口，见 UpdateRateEstimate。
  std::deque<std::pair<std::uint64_t, std::uint64_t>> rate_samples_;
  mutable SendQueueStats stats_;
};

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_SEND_QUEUE_HPP_
