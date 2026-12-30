// 消息通道：把「一条不可靠的字节流 socket」变成「可发可收消息 + 自动心跳 + 自动重连」的对象。
//
// 职责边界（这一层**只**做传输，不做协议）：
//   * 上行：SendMessage(载荷) → 入队 → Tick 里真正写 socket（单写者，避免两线程交错写坏帧）；
//     `Tick` 每次只写"内核这会儿吞得下"的那一部分（`Socket::SendSome`），剩下的下一拍继续。
//     为什么不是"等写完"：等就是阻塞在热循环里 —— 400 kbps 链路上实测一次写 4.9 KB 堵
//     1.25 秒，反馈样本于是迟到一秒以上（reports/NYCD-129.md §1）。慢链路上"这一拍写了多少"
//     才是事实，而队列深度（`send_queue_bytes`）就是背压本身。
//   * 下行：PollMessage 非阻塞取一条完整消息（半包/粘包由 framing 层处理）；
//   * 心跳：`heartbeat_ms` 内没发过东西就补一个**空载荷帧**；`heartbeat_ms × heartbeat_miss`
//     内没收到任何字节就判链路死亡并重连；
//   * 重连：指数退避（序列由协议常量推导，不另写一张表）；重连是**本层**的职责，
//     会话状态机只观察 state() 变化 —— 否则「重试循环」会在会话里再写一遍（两份必然分歧）。
//
// 心跳为什么用空载荷帧：它必须是**流内**的、可被 framing 识别的字节，否则重连/超时判定
// 要么依赖 OS 层 keepalive（默认 2 小时，没法用），要么在传输层发明第二种帧格式（两套解析器）。
// 任何真实消息的 JSON 至少是 `{}`（2 字节），所以 `长度 == 0` 不会与消息混淆。
//
// 线程模型（写清楚，因为这里最容易出「偶尔丢帧」）：
//   * `SendMessage` 可从任意线程调用（内部一把互斥锁保护队列）；
//   * `Tick` / `PollMessage` / `Close` 只能由**同一个**所有者线程调用；
//   * socket 的写只发生在 `Tick` 里 ⇒ 不会出现两条消息的字节交错。
//
// 时间单位：`Tick(uint64_t now_ms)` 是**毫秒**（与 protocol.toml 的心跳常量同单位）。
// 生产调用方传 `clock.NowUs() / 1000`；测试直接用 FakeClock 推进，**不 sleep**。

#ifndef NYCDESK_TRANSPORT_CHANNEL_HPP_
#define NYCDESK_TRANSPORT_CHANNEL_HPP_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/transport/framing.hpp"
#include "nycdesk/transport/message_sink.hpp"
#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace transport {

enum class ChannelState : std::uint8_t {
  Idle = 0,        // 还没拨过（或刚构造完）
  Connecting = 1,  // 正在拨 / 等待退避
  Open = 2,        // 链路可用
  Closed = 3,      // 被 Close() 显式关闭（终态，不可复活）
};

const char* ChannelStateName(ChannelState state) noexcept;

struct ChannelConfig {
  std::uint32_t connect_timeout_ms{3000};
  std::uint32_t io_timeout_ms{5000};
  // 心跳周期与丢失次数来自**协议常量**（Go 的 registry.HeartbeatTimeout 用的是同一对数字）。
  std::uint32_t heartbeat_ms{protocol::kHeartbeatMs};
  std::uint8_t heartbeat_miss{protocol::kHeartbeatMiss};
  // 重连退避序列（毫秒）。**留空 = 由 protocol 常量推导**（首个 = kReconnectBackoffMs[0]，
  // 逐次×2，封顶 kReconnectBackoffMs[1]）。留空是默认路径：另写一张 {500,1000,2000,5000}
  // 就是第二份事实源，改协议常量时它不会跟着变。
  std::vector<std::uint32_t> backoff_ms{};
  std::uint32_t max_message_bytes{kMaxMessageBytes};
  // 发送队列上限（字节）。超了 SendMessage 返回 Busy —— 宁可让调用方知道"发不出去"，
  // 也不要无界增长把进程撑死（慢链路 + 大消息时这是真实场景）。
  std::size_t send_queue_limit_bytes{static_cast<std::size_t>(kMaxMessageBytes) * 4u};
  // 接收队列消息条数上限。到上限就**停止读取 socket**（而不是丢消息）：
  // 停止读取会让 TCP 窗口关闭，对端自己就慢下来 —— 这是唯一的无损背压手段。
  // 丢消息会破坏会话层对"顺序 + 不丢"的假设，而丢链路至少是可诊断的。
  std::size_t rx_queue_limit_messages{1024};
};

struct ChannelStats {
  std::uint64_t messages_sent{0};
  std::uint64_t messages_received{0};
  std::uint64_t bytes_sent{0};
  std::uint64_t bytes_received{0};
  std::uint64_t heartbeats_sent{0};
  std::uint64_t heartbeats_received{0};
  // 因发送队列已满而跳过的空帧心跳次数（NYCD-350 F-10）：心跳也受
  // send_queue_limit_bytes 约束，不能绕过上限往缓冲里压字节。
  std::uint64_t heartbeats_suppressed{0};
  std::uint64_t opens{0};            // 成功建链次数（首次 + 每次重连）
  std::uint64_t reconnects{0};       // 建链次数 - 1
  std::uint64_t timeouts{0};         // 心跳超时判死的次数
  std::uint64_t send_rejected{0};    // 队列满被拒的次数（Busy）
  std::uint64_t receive_errors{0};   // 解析/IO 错误次数（每次都会导致重连）
  // 写 socket 报硬错误的次数（ECONNRESET/EPIPE 之类）。**不判死**（见 tx_stall_ms）：
  // 真断了下一步的读会报错，而一次写错误不足以宣布对端走了。留这个数是为了区分
  // "链路窄"（写 0 字节、错 0 次）与"写真的在报错"。
  std::uint64_t tx_write_errors{0};  // ★ 写 socket 这一跳的累计/最大阻塞时长（微秒）。
  //
  // 历史（2026-12-04 NYCD-129 加、NYCD-132 改）：旧实现一次把整个发送缓冲交给
  // `socket_->Send()`，发送缓冲满时它会同步阻塞到对端把窗口让出来 —— 400 kbps 链路上
  // 实测**一次写 4.9 KB 堵 1.25 秒**，那一拍里既写不出消息也读不到反馈样本。
  // 现在写走 `SendSome`（写一部分就返回），所以这两项应该恒 ≈0；留着是因为
  // **它必须是可观测的**：一旦有人把写改回阻塞路径，这两个数会立刻跳起来。
  std::uint64_t tx_blocked_us{0};
  std::uint64_t tx_blocked_max_us{0};
  std::uint64_t tx_flushes{0};
  // 当前「想写却一个字节都写不出去」已经持续了多久（毫秒），0 = 没有卡住。
  //
  // ★ 它**不是**死亡信号：慢链路上内核发送缓冲长期是满的，这是正常状态。
  //   旧实现把"写失败"当成链路死（一次 Timeout 就断开一条好链路），NYCD-132 删掉了那条判据，
  //   判死只看"心跳窗口内一个字节都没收到"（见 channel.cpp 的 Tick）。这一项是诊断：
  //   它和"对端静默"同时出现，才说明是两边都堵死了，而不是链路窄。
  std::uint64_t tx_stall_ms{0};
  std::uint64_t tx_stall_max_ms{0};
  // 采样瞬间的队列深度（P2-B3 观测项；不是累计量，读取时现算）。
  std::size_t send_queue_bytes{0};
  // 采样瞬间还压在发送缓冲里的**消息条数**（不是帧数）：一次 SendMessage 加一。
  // ★ 2026-12-03 由 send_queue_frames 改名（审查 6.1）：一条视频帧会被分片成上百条消息
  //   （1080p 的 IDR 约 141 条），按"帧"读它会在"1.7 KB 在飞"时就以为"2 帧在排队"。
  //   要按帧判积压就得另外按 MediaHeader 归集，别拿这个数做换算。
  std::size_t send_queue_messages{0};
  std::size_t rx_queue_messages{0};
};

// 拨号函数：成功时把新建的 socket 交给 out（所有权转移给 Channel）。
using DialFn = std::function<Status(Socket**)>;

class Channel : public MessageSink {
 public:
  virtual ~Channel() = default;

  // 入队一条消息（线程安全）。载荷会被包成帧。
  // 返回 Busy = 队列满（调用方可稍后重试）；InvalidArgument = 载荷超限或已关闭。
  virtual Status SendMessage(ByteSpan payload) = 0;

  // 入队一条敏感载荷（远程解锁口令等）：入队/背压/顺序语义与 SendMessage 完全相同，
  // 但实现必须保证这些字节交给 socket 后立刻从发送缓冲清零，Close/断链/析构时也清零
  // 未写出的残留 —— 不能把明文留在发送缓冲的堆块里。普通消息继续走 SendMessage，
  // 不为此多付擦除开销。实现不得把敏感载荷转发给 SendMessage 蒙混（那样就没有擦除）。
  virtual Status SendSensitiveMessage(ByteSpan payload) = 0;

  // MessageSink 的实现一律忽略分类：一条 TCP 流本来就没有"道"，通道里的顺序就是到达顺序。
  // 它存在只是为了让 wire 层能对着"一个发送口"编程 —— 会话层装的是分级队列，单测装的是通道。
  Status Send(SendClass /*cls*/, ByteSpan payload) override { return SendMessage(payload); }

  // 非阻塞取一条完整消息。无消息返回 NotFound。
  // 空载荷帧（心跳）在这里被吞掉，不会作为消息返回。
  virtual Status PollMessage(std::vector<std::uint8_t>* out) = 0;

  // 推进内部状态：拨号/重连/发送队列落盘/心跳/超时判定。单线程调用。
  virtual Status Tick(std::uint64_t now_ms) = 0;

  virtual ChannelState state() const = 0;
  virtual ChannelStats stats() const = 0;
  // 显式关闭（终态）。幂等。关闭后 SendMessage 返回 InvalidArgument、PollMessage 返回 NotFound。
  virtual void Close() = 0;
};

// 拨号建链（客户端侧）：第一次 Tick 才开始拨，失败按退避序列重试。
std::unique_ptr<Channel> MakeMessageChannel(DialFn dial, const ChannelConfig& config, Clock& clock);

// 已建链（服务端侧）：Accept 之后把 socket 交进来，初始状态即 Open。
// 为什么需要这个入口：服务端没有"拨号"动作，把 Accept 硬塞成 DialFn 会让重连语义错位
// （服务端重连 = 等下一个连接，而不是去拨对端）。
std::unique_ptr<Channel> MakeConnectedChannel(std::unique_ptr<Socket> socket, const ChannelConfig& config,
                                              Clock& clock);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_CHANNEL_HPP_
