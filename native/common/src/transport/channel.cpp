// 消息通道实现。设计理由见 channel.hpp 顶部注释（心跳=空帧、单写者、退避由协议常量推导）。

#include "nycdesk/transport/channel.hpp"

#include <algorithm>
#include <deque>
#include <utility>

namespace nycdesk {
namespace transport {
namespace {

// 退避序列：配置留空时由协议常量推导（首值 → 逐次×2 → 封顶）。
// 为什么不多写一张 {500,1000,2000,5000} 的表：那就是第二份事实源，
// 改 protocol.toml 的 reconnect_backoff_ms 时它不会跟着变，而两处不一致的表现是
// 「重连风暴」或「重连过慢」，都不好查。
std::vector<std::uint32_t> BuildBackoff(const ChannelConfig& config) {
  if (!config.backoff_ms.empty()) {
    return config.backoff_ms;
  }
  const std::uint32_t first = protocol::kReconnectBackoffMs.front();
  const std::uint32_t last = protocol::kReconnectBackoffMs.back();
  std::vector<std::uint32_t> out;
  std::uint32_t value = first == 0 ? 1 : first;
  out.push_back(value);
  // 上限 8 档：常量被配成病态值时不让这个循环变成无穷（500→1000→…→5000 只需 4 档）。
  while (out.size() < 8 && value < last) {
    value = (value > last / 2) ? last : value * 2;
    out.push_back(value);
  }
  return out;
}

class MessageChannel final : public Channel {
 public:
  MessageChannel(std::unique_ptr<Socket> socket, DialFn dial, ChannelConfig config, Clock& clock)
      : socket_(std::move(socket)),
        dial_(std::move(dial)),
        config_(std::move(config)),
        backoff_(BuildBackoff(config_)),
        clock_(clock) {
    if (config_.max_message_bytes == 0) {
      config_.max_message_bytes = kMaxMessageBytes;
    }
    if (config_.heartbeat_miss == 0) {
      config_.heartbeat_miss = 1;  // 0 次容错 = 每 Tick 判死，不是"永不超时"
    }
    reader_ = FrameReader(config_.max_message_bytes);
    now_ms_ = clock_.NowUs() / 1000u;
    if (socket_) {
      // recv 超时 0 = 非阻塞轮询（PollMessage 的语义要求；阻塞读会把调用方的 30fps 循环卡住）。
      (void)socket_->SetTimeout(0, config_.io_timeout_ms);
      state_ = ChannelState::Open;
      last_rx_ms_ = now_ms_;
      last_tx_ms_ = now_ms_;
      ++stats_.opens;
    }
  }

  Status SendMessage(ByteSpan payload) override {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) {
      return Status::InvalidArgument;
    }
    // 空载荷会被对端当成心跳吞掉 —— 那就成了"消息发出去了但对端永远收不到"，
    // 必须在这里拒收，而不是让它静默消失。
    if (IsEmpty(payload)) {
      return Status::InvalidArgument;
    }
    if (payload.size > static_cast<std::size_t>(config_.max_message_bytes)) {
      return Status::InvalidArgument;
    }
    const std::size_t queued = tx_buf_.size() - tx_offset_;
    if (queued + kFrameHeaderBytes + payload.size > config_.send_queue_limit_bytes) {
      ++stats_.send_rejected;
      return Status::Busy;
    }
    Status status = AppendFrame(payload, &tx_buf_);
    if (!IsOk(status)) {
      return status;
    }
    ++pending_messages_;
    return Status::Ok;
  }

  Status PollMessage(std::vector<std::uint8_t>* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) {
      return Status::NotFound;
    }
    if (rx_queue_.empty() && state_ == ChannelState::Open && socket_ != nullptr) {
      // 没调用 Tick 的调用方也要能收到消息（有的集成方只轮询不驱动时钟）：
      // 这里补一次有界泵，而不是要求"必须先 Tick 再 Poll"这种隐形顺序。
      const Status status = PumpAvailableLocked();
      if (!IsOk(status)) {
        return status;  // 链路已判死（PumpAvailableLocked 内部做过 LinkLost）
      }
    }
    if (rx_queue_.empty()) {
      return Status::NotFound;
    }
    *out = std::move(rx_queue_.front());
    rx_queue_.pop_front();
    ++stats_.messages_received;
    return Status::Ok;
  }

  Status Tick(std::uint64_t now_ms) override {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) {
      return Status::Ok;
    }
    now_ms_ = now_ms;
    if (socket_ == nullptr) {
      const Status connected = ConnectStepLocked(now_ms);
      if (socket_ == nullptr) {
        return connected;  // 还没连上：这一步没有别的可做
      }
      // 连上了就继续往下走，让**同一拍**把积压的队列写出去 ——
      // 否则"连上后的第一个 Tick 什么都不发"，调用方会以为消息丢了。
    }
    const Status flushed = FlushLocked();
    if (!IsOk(flushed)) {
      LinkLostLocked(now_ms);
      return flushed;
    }
    // 先把可读的字节全部泵进 rx 队列：**存活判定必须基于"真的收到了字节"**，
    // 而不是基于"应用层有没有调 PollMessage"——否则一个忙于渲染、暂时没轮询的调用方
    // 会把好链路判死，然后无谓地重连。
    const Status pumped = PumpAvailableLocked();
    if (socket_ == nullptr) {
      return IsOk(pumped) ? Status::IoError : pumped;  // 泵的时候链路就断了
    }
    // 心跳：这段时间没发过任何字节就补一个空帧（对端用它续命，不会当成消息）。
    if (now_ms >= last_tx_ms_ && now_ms - last_tx_ms_ >= config_.heartbeat_ms) {
      std::uint8_t header[kFrameHeaderBytes] = {0, 0, 0, 0};
      const Status status = socket_->Send(MakeSpan(header, sizeof(header)));
      if (!IsOk(status)) {
        LinkLostLocked(now_ms);
        return status;
      }
      last_tx_ms_ = now_ms;
      ++stats_.heartbeats_sent;
    }
    // 无损背压（R-12）：rx 队列满时我们主动停读，对端会被 TCP 窗口拖慢，
    // 这段时间「没收到字节」是预期行为，不能据此判链死；把存活计时前移，
    // 等应用把队列消费下去后从当前时刻重新计时。
    if (rx_queue_.size() >= config_.rx_queue_limit_messages) {
      last_rx_ms_ = now_ms;
      return Status::Ok;
    }
    // 存活判定：`heartbeat_ms × heartbeat_miss` 内一个字节都没收到 → 判死。
    const std::uint64_t silence_limit =
        static_cast<std::uint64_t>(config_.heartbeat_ms) * static_cast<std::uint64_t>(config_.heartbeat_miss);
    if (now_ms >= last_rx_ms_ && now_ms - last_rx_ms_ >= silence_limit) {
      ++stats_.timeouts;
      LinkLostLocked(now_ms);
      return Status::Timeout;
    }
    return Status::Ok;
  }

  ChannelState state() const override {
    std::lock_guard<std::mutex> lock(mu_);
    return state_;
  }

  ChannelStats stats() const override {
    std::lock_guard<std::mutex> lock(mu_);
    ChannelStats snapshot = stats_;
    snapshot.send_queue_bytes = tx_buf_.size() - tx_offset_;
    snapshot.send_queue_messages = pending_messages_;
    snapshot.rx_queue_messages = rx_queue_.size();
    return snapshot;
  }

  void Close() override {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_) {
      return;
    }
    closed_ = true;
    state_ = ChannelState::Closed;
    if (socket_ != nullptr) {
      socket_->Close();
      socket_.reset();
    }
    reader_.Reset();
    tx_buf_.clear();
    tx_offset_ = 0;
    pending_messages_ = 0;
    rx_queue_.clear();
  }

 private:
  // 拨号/退避推进。返回 Ok 表示"这一步没有错误"（不代表已连上）。
  Status ConnectStepLocked(std::uint64_t now_ms) {
    if (dial_ == nullptr) {
      // 已建链的服务端通道丢了 socket，且没有拨号能力：终态关闭，由外层重新 Accept。
      state_ = ChannelState::Closed;
      closed_ = true;
      return Status::IoError;
    }
    if (state_ == ChannelState::Idle) {
      state_ = ChannelState::Connecting;
    }
    if (state_ == ChannelState::Connecting && now_ms < next_attempt_ms_) {
      return Status::Ok;  // 还在退避窗口里
    }
    Socket* raw = nullptr;
    const Status status = dial_(&raw);
    if (!IsOk(status) || raw == nullptr) {
      if (raw != nullptr) {
        raw->Close();
        delete raw;  // DialFn 只在 Ok 时转移所有权，失败却给了指针 = 平台实现违约，这里兜住
      }
      // 失败尝试不单独计数：`reconnects` 的语义是"重新建链**成功**的次数"，
      // 失败的尝试看 `state()` 是否卡在 Connecting + 日志里的 DialTcp 错误。
      const std::size_t index = std::min<std::size_t>(attempt_, backoff_.size() - 1);
      next_attempt_ms_ = now_ms + backoff_[index];
      ++attempt_;
      return IsOk(status) ? Status::IoError : status;    }
    socket_.reset(raw);
    (void)socket_->SetTimeout(0, config_.io_timeout_ms);
    reader_.Reset();
    state_ = ChannelState::Open;
    ++stats_.opens;
    if (stats_.opens > 1) {
      ++stats_.reconnects;
    }
    last_tx_ms_ = now_ms;
    last_rx_ms_ = now_ms;  // 刚连上就判超时是经典误杀
    attempt_ = 0;
    return Status::Ok;
  }

  // 把队列里的字节尽量写出去。Send 是"全量或错误"，所以成功即整块写完。
  Status FlushLocked() {
    if (tx_offset_ >= tx_buf_.size()) {
      tx_buf_.clear();
      tx_offset_ = 0;
      return Status::Ok;
    }
    const ByteSpan span = MakeSpan(tx_buf_.data() + tx_offset_, tx_buf_.size() - tx_offset_);
    // 这一跳的墙钟耗时就是"发送侧被链路卡住多久"（见 ChannelStats::tx_blocked_us 的注释）。
    // 用 MonotonicUs 而不是注入的 Clock：阻塞的是系统调用本身，与 FakeClock 的测试语义无关。
    const std::uint64_t block_begin_us = MonotonicUs();
    const Status status = socket_->Send(span);
    const std::uint64_t block_us = MonotonicUs() - block_begin_us;
    stats_.tx_blocked_us += block_us;
    if (block_us > stats_.tx_blocked_max_us) {
      stats_.tx_blocked_max_us = block_us;
    }
    ++stats_.tx_flushes;
    if (!IsOk(status)) {
      return status;
    }
    stats_.bytes_sent += static_cast<std::uint64_t>(span.size);
    stats_.messages_sent += static_cast<std::uint64_t>(pending_messages_);
    pending_messages_ = 0;
    tx_buf_.clear();
    tx_offset_ = 0;
    last_tx_ms_ = now_ms_;
    return Status::Ok;
  }

  // 把当前可读的字节泵进 rx 队列。**到队列上限就停止读**（无损背压：TCP 窗口会关，对端自己慢下来）。
  // 每拍最多 4 轮，避免一次 Tick 被对端一次性倒出的大量数据拖住（30fps 循环里 Tick 必须快）。
  Status PumpAvailableLocked() {
    Status last = Status::Timeout;
    for (int round = 0; round < 4; ++round) {
      if (rx_queue_.size() >= config_.rx_queue_limit_messages) {
        return Status::Ok;  // 队列满 → 先不读了
      }
      last = PumpLocked();
      if (last == Status::Timeout || !IsOk(last)) {
        break;
      }
    }
    if (!IsOk(last) && last != Status::Timeout) {
      LinkLostLocked(now_ms_);
      return last;
    }
    return Status::Ok;
  }

  // 从 socket 读一批字节并解析成帧；完整帧进 rx 队列，空帧当心跳吞掉。
  Status PumpLocked() {
    // 读缓冲从 4 KB 提到 64 KB：一条文件块消息 base64 后约 87 KB，4 KB 的 scratch 意味着
    // 每块要 22 次 select+recv 才攒齐，接收端一半时间花在系统调用上（实测宿主→客户端
    // 每 64 KB 摊到 ~9.5 ms）。64 KB 与 TCP 发送缓冲同量级，一次就能吞掉大半个消息。
    std::uint8_t scratch[65536];
    std::size_t got = 0;
    const Status status = socket_->Recv(scratch, sizeof(scratch), &got);
    if (status == Status::Timeout) {
      return Status::Timeout;  // 正常空轮询
    }
    if (!IsOk(status)) {
      ++stats_.receive_errors;
      return status;
    }
    if (got == 0) {
      return Status::Timeout;
    }
    stats_.bytes_received += static_cast<std::uint64_t>(got);
    // 收到任何字节（含心跳帧）都算"链路还活着" —— 这正是心跳要证明的事。
    last_rx_ms_ = now_ms_;
    frames_.clear();
    const Status fed = reader_.Feed(MakeSpan(scratch, got), &frames_);
    if (!IsOk(fed)) {
      ++stats_.receive_errors;
      return fed;  // 超长/错位：broken 之后必须重连
    }
    for (std::vector<std::uint8_t>& frame : frames_) {
      if (frame.empty()) {
        ++stats_.heartbeats_received;  // 空帧 = 传输层心跳，不下交
        continue;
      }
      rx_queue_.push_back(std::move(frame));
    }
    return Status::Ok;
  }

  // 链路判死：关 socket、丢发送缓冲、回到 Connecting（或对服务端通道直接终态关闭）。
  void LinkLostLocked(std::uint64_t now_ms) {
    if (socket_ != nullptr) {
      socket_->Close();
      socket_.reset();
    }
    reader_.Reset();
    // 未写出的字节**丢弃**，不跨连接续写：对端已经是另一条连接，
    // 续写半条消息会把新连接的第一帧写坏（比丢消息严重得多）。
    tx_buf_.clear();
    tx_offset_ = 0;
    pending_messages_ = 0;
    // ⚠ **不清 rx 队列**：里面是已经完整解析出来的消息，对端确实发出去了。
    // 链路断了就丢掉它们，等于惩罚"接收方慢了一拍"——而 P1-3 的判据正是"零丢失"。
    // 重连后的新旧顺序由上层按 seq 判断，传输层不替它猜。
    if (dial_ == nullptr) {
      state_ = ChannelState::Closed;
      closed_ = true;
      return;
    }
    state_ = ChannelState::Connecting;
    const std::size_t index = std::min<std::size_t>(attempt_, backoff_.size() - 1);
    next_attempt_ms_ = now_ms + backoff_[index];
    ++attempt_;
  }

  mutable std::mutex mu_;
  std::unique_ptr<Socket> socket_;
  DialFn dial_;
  ChannelConfig config_;
  std::vector<std::uint32_t> backoff_;
  Clock& clock_;

  FrameReader reader_{kMaxMessageBytes};
  std::vector<std::uint8_t> tx_buf_;
  std::size_t tx_offset_{0};
  std::size_t pending_messages_{0};
  std::deque<std::vector<std::uint8_t>> rx_queue_;
  std::vector<std::vector<std::uint8_t>> frames_;

  ChannelState state_{ChannelState::Idle};
  bool closed_{false};
  std::uint64_t now_ms_{0};
  std::uint64_t last_tx_ms_{0};
  std::uint64_t last_rx_ms_{0};
  std::uint64_t next_attempt_ms_{0};
  std::size_t attempt_{0};
  ChannelStats stats_{};
};

}  // namespace

const char* ChannelStateName(ChannelState state) noexcept {
  switch (state) {
    case ChannelState::Idle:
      return "Idle";
    case ChannelState::Connecting:
      return "Connecting";
    case ChannelState::Open:
      return "Open";
    case ChannelState::Closed:
      return "Closed";
  }
  return "Unknown";
}

std::unique_ptr<Channel> MakeMessageChannel(DialFn dial, const ChannelConfig& config, Clock& clock) {
  return std::unique_ptr<Channel>(new MessageChannel(nullptr, std::move(dial), config, clock));
}

std::unique_ptr<Channel> MakeConnectedChannel(std::unique_ptr<Socket> socket, const ChannelConfig& config,
                                              Clock& clock) {
  return std::unique_ptr<Channel>(new MessageChannel(std::move(socket), DialFn{}, config, clock));
}

}  // namespace transport
}  // namespace nycdesk
