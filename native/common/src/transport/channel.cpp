// 消息通道实现。设计理由见 channel.hpp 顶部注释（心跳=空帧、单写者、退避由协议常量推导）。

#include "nycdesk/transport/channel.hpp"

#include <algorithm>
#include <deque>
#include <utility>

#include "nycdesk/common/zeroize.hpp"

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
        backoff_(BuildBackoff(config_)) {
    if (config_.max_message_bytes == 0) {
      config_.max_message_bytes = kMaxMessageBytes;
    }
    if (config_.heartbeat_miss == 0) {
      config_.heartbeat_miss = 1;  // 0 次容错 = 每 Tick 判死，不是"永不超时"
    }
    reader_ = FrameReader(config_.max_message_bytes);
    now_ms_ = clock.NowUs() / 1000u;
    if (socket_) {
      // recv 超时 0 = 非阻塞轮询（PollMessage 的语义要求；阻塞读会把调用方的 30fps 循环卡住）。
      (void)socket_->SetTimeout(0, config_.io_timeout_ms);
      state_ = ChannelState::Open;
      last_rx_ms_ = now_ms_;
      last_tx_ms_ = now_ms_;
      ++stats_.opens;
    }
  }

  Status SendMessage(ByteSpan payload) override { return EnqueueFrame(payload, false); }

  Status SendSensitiveMessage(ByteSpan payload) override { return EnqueueFrame(payload, true); }

  ~MessageChannel() override {
    // 没走 Close 就被销毁（异常/早退路径）：先把缓冲里没写出的敏感字节清零，再释放堆块。
    WipePendingSensitiveLocked();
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
    // 写一部分就返回（SendSome 不等待）。**写失败不再判链路死**（NYCD-132）：
    //   旧的判据是"写不出去 → 断开重连"，而 400 kbps 链路上一次写会堵 1.25 秒直接被判超时，
    //   于是一条完好的链路被自己写堵的这件事杀掉。写侧现在只提供两个事实：
    //   「这一拍写了多少」（进 bytes_sent）与「卡了多久」（tx_stall_ms，诊断）。
    //   链路死活的唯一事实源是"对端还发不发光字节"（下面的心跳超时）。
    //   硬错误同理不上断链：真断了下一步的 Recv 会报错（那是读侧的事实），
    //   而只凭一次写错误就丢弃整个发送缓冲，等于替对端宣布它走了。
    const Status flushed = FlushLocked();
    if (!IsOk(flushed)) {
      ++stats_.tx_write_errors;
      return flushed;   // 如实上报，但不在这里断链
    }
    // 先把可读的字节全部泵进 rx 队列：**存活判定必须基于"真的收到了字节"**，
    // 而不是基于"应用层有没有调 PollMessage"——否则一个忙于渲染、暂时没轮询的调用方
    // 会把好链路判死，然后无谓地重连。
    const Status pumped = PumpAvailableLocked();
    if (socket_ == nullptr) {
      return IsOk(pumped) ? Status::IoError : pumped;  // 泵的时候链路就断了
    }
    // 心跳：这段时间没发过任何字节就补一个空帧（对端用它续命，不会当成消息）。
    // ★ 它走**发送队列**（NYCD-132）：直接写 socket 会和"写一部分"打架 ——
    //   4 字节的空帧被写进去 2 字节，整条流就错位了。进队列之后由 FlushLocked 按序写完。
    if (now_ms >= last_tx_ms_ && now_ms - last_tx_ms_ >= config_.heartbeat_ms) {
      // 心跳也受发送队列上限约束（NYCD-350 F-10）：绕过上限会让「队列有界」的承诺
      // 在心跳路径上失效。超限就跳过本次心跳并计数，last_tx_ms_ 不前移 —— 队列一有
      // 空间下一拍就会补发。
      const std::size_t queued = tx_buf_.size() - tx_offset_;
      if (queued + kFrameHeaderBytes > config_.send_queue_limit_bytes) {
        ++stats_.heartbeats_suppressed;
      } else {
        // 心跳是**长度 0 的帧**（`[0,0,0,0]`），不是"4 字节载荷的消息"——
        // 用 AppendFrame 包一层会变成一条 4 字节的真消息，对端会把它当业务消息下交
        // （channel_heartbeat_sent_after_interval 先红过一次）。
        // 不记进 msg_ends_：那是业务消息的边界表，记进去会让 messages_sent 把心跳
        // 也数成一条消息（故障时观测数字虚高）。
        if (!sensitive_ranges_.empty()) {
          EnsureTxCapacityLocked(tx_buf_.size() + kFrameHeaderBytes);
        }
        std::uint8_t header[kFrameHeaderBytes] = {0, 0, 0, 0};
        tx_buf_.insert(tx_buf_.end(), header, header + sizeof(header));
        last_tx_ms_ = now_ms;
        ++stats_.heartbeats_sent;
        (void)FlushLocked();   // 顺手把包括心跳在内的积压推一次，别等下一拍
      }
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
    snapshot.send_queue_messages = msg_ends_.size();
    snapshot.rx_queue_messages = rx_queue_.size();
    // 「卡了多久」是状态量不是累计量：读取时现算，否则调用方拿到的会是上一拍的旧值。
    if (tx_stalled_ && now_ms_ >= tx_stall_since_ms_) {
      snapshot.tx_stall_ms = now_ms_ - tx_stall_since_ms_;
    }
    if (snapshot.tx_stall_ms > snapshot.tx_stall_max_ms) {
      snapshot.tx_stall_max_ms = snapshot.tx_stall_ms;
    }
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
    WipePendingSensitiveLocked();
    tx_buf_.clear();
    msg_ends_.clear();
    tx_offset_ = 0;
    tx_stalled_ = false;
    tx_stall_since_ms_ = 0;
    rx_queue_.clear();
  }

 private:
  // 入队一条消息（内部加锁）：sensitive=true 时把这一帧在 tx_buf_ 里的区间登记下来，
  // 由 FlushLocked/Close/断链/析构负责清零（见 channel.hpp 的 SendSensitiveMessage）。
  Status EnqueueFrame(ByteSpan payload, bool sensitive) {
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
    // 敏感帧在途时扩容必须走 EnsureTxCapacityLocked：std::vector 扩容会复制后释放旧块，
    // 旧块里没写出的口令会留在堆里。普通消息不经过这个分支（不付额外分配/清零）。
    if (!sensitive_ranges_.empty()) {
      EnsureTxCapacityLocked(tx_buf_.size() + kFrameHeaderBytes + payload.size);
    }
    const std::size_t frame_begin = tx_buf_.size();
    Status status = AppendFrame(payload, &tx_buf_);
    if (!IsOk(status)) {
      return status;
    }
    if (sensitive) {
      sensitive_ranges_.emplace_back(frame_begin, tx_buf_.size());
    }
    // 记下这条消息在缓冲里的结束位置：写只写了一部分时，只有"整条都出去了"才算发出去
    // （见 FlushLocked 里对 messages_sent 的说明）。
    msg_ends_.push_back(tx_buf_.size());
    return Status::Ok;
  }

  // 把 [from, to) 里已交给 socket 的敏感字节清零，并裁掉已消费完的区间。
  // 敏感区间按入队顺序升序且互不重叠，所以只从队头扫。
  void WipeConsumedSensitiveLocked(std::size_t from, std::size_t to) {
    while (!sensitive_ranges_.empty()) {
      auto& range = sensitive_ranges_.front();
      if (range.first >= to) {
        break;
      }
      const std::size_t wipe_begin = std::max(range.first, from);
      const std::size_t wipe_end = std::min(range.second, to);
      if (wipe_begin < wipe_end) {
        SecureZero(tx_buf_.data() + wipe_begin, wipe_end - wipe_begin);
      }
      if (range.second <= to) {
        sensitive_ranges_.pop_front();
      } else {
        range.first = to;
        break;
      }
    }
  }

  // 丢弃发送缓冲前把还没写出的敏感字节全部清零（Close / 断链 / 析构 / 清空缓冲）。
  void WipePendingSensitiveLocked() {
    for (const auto& range : sensitive_ranges_) {
      if (range.first < range.second && range.second <= tx_buf_.size()) {
        SecureZero(tx_buf_.data() + range.first, range.second - range.first);
      }
    }
    sensitive_ranges_.clear();
  }

  // 发送缓冲扩容前自己换块并清零旧块：std::vector 扩容会把旧内容复制到新块后直接释放
  // 旧块，旧块里若还压着未发出的敏感字节，释放后明文就留在堆里了。只在敏感帧在途时调用。
  void EnsureTxCapacityLocked(std::size_t needed) {
    if (needed <= tx_buf_.capacity()) {
      return;
    }
    std::vector<std::uint8_t> grown;
    grown.reserve(std::max(needed, tx_buf_.capacity() * 2));
    grown.insert(grown.end(), tx_buf_.begin(), tx_buf_.end());
    if (!tx_buf_.empty()) {
      SecureZero(tx_buf_.data(), tx_buf_.size());
    }
    tx_buf_.swap(grown);
  }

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

  // 把队列里的字节**尽量**写出去：这一拍能写多少写多少，写不动的留在缓冲里（NYCD-132）。
  // 返回值只区分「没有错误」与「硬错误」；写 0 字节是正常状态，不是错误。
  Status FlushLocked() {
    const bool has_bytes = tx_offset_ < tx_buf_.size();
    if (!has_bytes) {
      WipePendingSensitiveLocked();
      tx_buf_.clear();
      tx_offset_ = 0;
      // 即使本层没有新明文也要给 TLS 记录层一次推进机会：上一拍加密进 out_pending_ 的
      // 记录可能只写出去一部分（NYCD-331），不调这一下尾巴永远留在那里。
      // 空 span 的写错误不改本拍语义：链路死活由读侧判，下一拍还会再试。
      std::size_t ignored = 0;
      (void)socket_->SendSome(ByteSpan{}, &ignored);
      return Status::Ok;
    }
    // 有字节要发就把"最后发过东西"的时刻前移：心跳的意义是让对端知道我们还在，
    // 而我们已经有消息排在它前面 —— 再塞一个空帧只会排在同一个队尾。
    last_tx_ms_ = now_ms_;
    const ByteSpan span = MakeSpan(tx_buf_.data() + tx_offset_, tx_buf_.size() - tx_offset_);
    // 这一跳的墙钟耗时现在应该 ≈0（SendSome 不等待）；量它是因为"改回阻塞路径"这件事
    // 必须立刻在日志里看得见（见 ChannelStats::tx_blocked_us）。
    // 用 MonotonicUs 而不是注入的 Clock：阻塞的是系统调用本身，与 FakeClock 的测试语义无关。
    const std::uint64_t block_begin_us = MonotonicUs();
    std::size_t written = 0;
    const Status status = socket_->SendSome(span, &written);
    const std::uint64_t block_us = MonotonicUs() - block_begin_us;
    stats_.tx_blocked_us += block_us;
    if (block_us > stats_.tx_blocked_max_us) {
      stats_.tx_blocked_max_us = block_us;
    }
    ++stats_.tx_flushes;
    // SendSome 的契约：*written 的字节已经交给本层，无论返回 Ok 还是 Busy 都不许再发。
    // 以前非 Ok 直接 return、不推进 tx_offset_，下一拍把已写出的半条消息重发一遍。
    if (written > 0) {
      stats_.bytes_sent += static_cast<std::uint64_t>(written);
      const std::size_t previous_offset = tx_offset_;
      tx_offset_ += written;
      // 已经交给 socket 的敏感字节立刻从缓冲里抹掉（只抹已消费区，没写完的还得留着发）。
      WipeConsumedSensitiveLocked(previous_offset, tx_offset_);
      tx_stalled_ = false;
      tx_stall_since_ms_ = 0;
      // 只有**整条消息**都写出去才算"发出去了"：消息边界记在 msg_ends_ 里，
      // 否则半条消息也会被记进 messages_sent（数字会虚高，故障时看不出丢了多少）。
      while (!msg_ends_.empty() && msg_ends_.front() <= tx_offset_) {
        msg_ends_.pop_front();
        ++stats_.messages_sent;
      }
    } else if (!tx_stalled_) {
      tx_stalled_ = true;
      tx_stall_since_ms_ = now_ms_;
    }
    if (status == Status::Busy) {
      return Status::Ok;  // 本层缓冲满 = 背压，不是写错误
    }
    if (!IsOk(status)) {
      return status;
    }
    if (tx_offset_ >= tx_buf_.size()) {
      WipePendingSensitiveLocked();
      tx_buf_.clear();
      tx_offset_ = 0;
      msg_ends_.clear();
    }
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
    WipePendingSensitiveLocked();
    tx_buf_.clear();
    msg_ends_.clear();
    tx_offset_ = 0;
    tx_stalled_ = false;
    tx_stall_since_ms_ = 0;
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

  FrameReader reader_{kMaxMessageBytes};
  std::vector<std::uint8_t> tx_buf_;
  // 敏感帧在 tx_buf_ 里还没写出的区间 [begin, end)，升序且互不重叠。
  std::deque<std::pair<std::size_t, std::size_t>> sensitive_ranges_;
  std::size_t tx_offset_{0};
  // 每条还没写完的消息在 tx_buf_ 里的结束偏移（升序）。写只写了前半条时它不动，
  // 所以 messages_sent 数的是**真的整条发出去**的条数。
  std::deque<std::size_t> msg_ends_;
  /** 当前这一波「想写却写不出一个字节」是否还在持续。 */
  bool tx_stalled_{false};
  /** 这一波的起始时刻（毫秒）。 */
  std::uint64_t tx_stall_since_ms_{0};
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
