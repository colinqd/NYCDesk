// 可靠有序 UDP 字节流的唯一实现（见 udp_stream.hpp 的格式与取舍说明）。
//
// 三块状态机写在同一个类里是刻意的：发送窗口、接收重组、重传定时器共享"这一拍收到了
// 什么、还差什么"这一份事实。拆成三个对象就要在它们之间同步这份事实，而最常见的错
// （重传了已确认的片、或者永远卡在第一个空洞）恰恰出在这个同步上。

#include "nycdesk/transport/udp_stream.hpp"

#include <algorithm>
#include <cstring>
#include <deque>
#include <map>
#include <vector>

#include "be_wire.hpp"
#include "nycdesk/transport/udp_punch_wire.hpp"

namespace nycdesk {
namespace transport {
namespace {

// 初始窗口 10 片（≈ 11.8 KB）：RFC 6928 的值，够一次 TLS 握手在一个 RTT 内跑完。
constexpr double kInitialCwnd = 10.0;
constexpr double kInitialSsthresh = 64.0;
constexpr double kMaxCwnd = 256.0;
constexpr std::uint32_t kFastRetransmitDupAcks = 3;
constexpr std::uint32_t kMaxDatagramsPerPump = 64;
constexpr std::uint32_t kMaxSegmentsPerSend = 32;

struct SentSegment {
  std::vector<std::uint8_t> data;
  bool acked{false};
  std::uint32_t last_sent_ms{0};
};

class UdpStreamImpl final : public UdpStreamSocket {
 public:
  UdpStreamImpl(std::unique_ptr<UdpSocket> socket, const UdpAddress& peer, std::uint64_t ticket,
                const UdpStreamConfig& config, Clock& clock)
      : socket_(std::move(socket)), peer_(peer), ticket_(ticket), config_(config), clock_(clock) {
    // mtu == 0 是"用缺省值"：归一化必须在算载荷与分配接收缓冲**之前**做。
    // 旧实现只给 rx_ 回退到 kUdpStreamMtu，payload_per_segment_ 却按 0 算成 1 字节 ——
    // 零初始化的配置会把 1 KiB 拆成 1000+ 片（NYCD-350 F-08）。
    const std::uint16_t mtu = config_.mtu == 0 ? kUdpStreamMtu : config_.mtu;
    const std::size_t header = kUdpStreamHeaderBytes;
    payload_per_segment_ = mtu > header ? static_cast<std::size_t>(mtu) - header : 1;
    cwnd_ = kInitialCwnd;
    ssthresh_ = kInitialSsthresh;
    rto_ms_ = config_.rto_ms == 0 ? 200 : config_.rto_ms;
    rx_.resize(mtu);
  }

  ~UdpStreamImpl() override { Close(); }

  Status Send(ByteSpan data) override {
    std::size_t offset = 0;
    const std::uint32_t deadline = NowMs() + send_timeout_ms_;
    while (offset < data.size) {
      std::size_t accepted = 0;
      const Status status = SendSome(MakeSpan(data.data + offset, data.size - offset), &accepted);
      offset += accepted;
      if (offset >= data.size) {
        return Status::Ok;
      }
      if (!IsOk(status)) {
        return status;
      }
      if (NowMs() >= deadline) {
        return Status::Timeout;
      }
      Pump(NowMs(), 1);
    }
    return Status::Ok;
  }

  Status SendSome(ByteSpan data, std::size_t* sent) override {
    if (sent == nullptr) {
      return Status::InvalidArgument;
    }
    *sent = 0;
    if (closed_) {
      return Status::IoError;
    }
    CompactTxBuffer();
    const std::size_t queued = tx_buffer_.size() - tx_offset_;
    const std::size_t space = queued >= config_.tx_buffer_limit_bytes ? 0 : config_.tx_buffer_limit_bytes - queued;
    const std::size_t accepted = std::min(space, data.size);
    if (accepted > 0) {
      tx_buffer_.insert(tx_buffer_.end(), data.data, data.data + accepted);
    }
    *sent = accepted;
    Pump(NowMs(), 0);
    // 与 Socket::SendSome 的契约一致：Ok 只表示"这次调用没出错"，*sent 是已经收下的字节数；
    // 缓冲满时 *sent 可能小于 data.size（甚至为 0），调用方从 data.data + *sent 继续。
    // 以前这里返回 Busy，而 Channel / TLS 记录层都把非 Ok 当硬错误且不消费 *sent ——
    // 下一拍把已经收下的半条记录重发一遍，对端 TLS 记录 MAC 直接失败（NYCD-331）。
    return Status::Ok;
  }

  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    if (got == nullptr || (out == nullptr && cap != 0)) {
      return Status::InvalidArgument;
    }
    *got = 0;
    if (closed_) {
      return Status::IoError;
    }
    const std::uint32_t deadline = NowMs() + recv_timeout_ms_;
    for (;;) {
      Pump(NowMs(), 0);
      if (!rx_bytes_.empty()) {
        return Deliver(out, cap, got);
      }
      const std::uint32_t now = NowMs();
      if (now >= deadline) {
        return Status::Timeout;
      }
      const std::uint32_t wait = std::min(deadline - now, config_.recv_poll_slice_ms);
      Pump(now, wait);
      if (!rx_bytes_.empty()) {
        return Deliver(out, cap, got);
      }
    }
  }

  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    recv_timeout_ms_ = recv_ms;
    send_timeout_ms_ = send_ms;
    return Status::Ok;
  }

  void Close() override {
    if (closed_) {
      return;
    }
    closed_ = true;
    if (socket_ != nullptr) {
      socket_->Close();
      socket_.reset();
    }
  }

  UdpStreamStats stats() const override {
    UdpStreamStats result = stats_;
    result.cwnd_segments = static_cast<std::uint32_t>(cwnd_);
    result.rto_current_ms = rto_ms_;
    result.rx_waiting_for = recv_next_;
    result.tx_unacked = static_cast<std::uint32_t>(inflight_.size());
    return result;
  }

  UdpAddress peer() const override { return peer_; }

  void PumpFirstBytes(std::uint32_t wait_ms) override {
    const std::uint32_t deadline = NowMs() + wait_ms;
    for (;;) {
      Pump(NowMs(), 0);
      if (!rx_bytes_.empty() || closed_) {
        return;
      }
      const std::uint32_t now = NowMs();
      if (now >= deadline) {
        return;
      }
      // 与 Recv 同一切片：控制权按 recv_poll_slice_ms 拿回，调用方能按自己的节奏判超时。
      Pump(now, std::min(deadline - now, config_.recv_poll_slice_ms));
      if (!rx_bytes_.empty() || closed_) {
        return;
      }
    }
  }

 private:
  std::uint32_t NowMs() const { return static_cast<std::uint32_t>(clock_.NowUs() / 1000u); }

  Status Deliver(void* out, std::size_t cap, std::size_t* got) {
    const std::size_t count = std::min(cap, rx_bytes_.size());
    for (std::size_t index = 0; index < count; ++index) {
      static_cast<std::uint8_t*>(out)[index] = rx_bytes_.front();
      rx_bytes_.pop_front();
    }
    *got = count;
    return Status::Ok;
  }

  void CompactTxBuffer() {
    // 只在已消费部分足够大时才搬一次：每片都 erase 开头会让 1 MiB 的发送变成 O(n²)。
    if (tx_offset_ > 0 && (tx_offset_ >= 65536 || tx_offset_ == tx_buffer_.size())) {
      tx_buffer_.erase(tx_buffer_.begin(), tx_buffer_.begin() + static_cast<std::ptrdiff_t>(tx_offset_));
      tx_offset_ = 0;
    }
  }

  // 一次推进：收包 → （必要时）回确认 → 重传 → 发新片。
  void Pump(std::uint32_t now_ms, std::uint32_t wait_ms) {
    if (closed_ || socket_ == nullptr) {
      return;
    }
    for (std::uint32_t index = 0; index < kMaxDatagramsPerPump; ++index) {
      UdpAddress from;
      std::size_t got = 0;
      const Status status = socket_->RecvFrom(rx_.data(), rx_.size(), &got, &from,
                                             index == 0 ? wait_ms : 0);
      if (status != Status::Ok) {
        break;
      }
      HandleDatagram(now_ms, got, from);
    }
    SendAckIfPending(now_ms);
    MaybeRetransmit(now_ms);
    SendNewSegments(now_ms);
  }

  void HandleDatagram(std::uint32_t now_ms, std::size_t size, const UdpAddress& from) {
    ++stats_.segments_received;
    // 打洞探测包：**本端已经宣布打通、但被调度得更晚的那一端还在凑它那 2 条 ack**。
    // 那之后它发出的探测只会落到这条流上——流若当外来包丢掉，它永远凑不满，
    // 表现是「本端已打通、对端打洞超时」（CI 原文：收到 2 个探测 / 1 个 ack，NYCD-250）。
    // 回一条 ack（16 字节，原样带回 token）既让对端拿得到第二条证据，也让 NAT 映射保持热。
    // 只有同一张票据的探测才回：票不对的一律仍按外来包丢弃。
    PunchDatagram probe;
    if (DecodePunchDatagram(rx_.data(), size, &probe) && probe.ticket == ticket_) {
      if (probe.kind == kPunchKindProbe) {
        std::uint8_t ack[kPunchDatagramBytes] = {0};
        EncodePunchDatagram(kPunchKindAck, probe.token, ticket_, ack);
        socket_->SendTo(from, MakeSpan(ack, sizeof(ack)));
        ++stats_.punch_probes_answered;
      }
      // ack 也吞掉：它不是字节流的一部分，交给上层只会变成一条永远解不开的"业务消息"。
      return;
    }
    if (size < kUdpStreamHeaderBytes) {
      ++stats_.foreign_datagrams;
      return;
    }
    if (wire::ReadU64(rx_.data()) != ticket_) {
      // 端口上来历不明的数据报（上一次会话的残留、扫描器、别人的流）：每一片都必须对票据，
      // 否则"重连之后旧的重传把新会话的序号打乱"会成为一类只在长期运行里出现的故障。
      ++stats_.foreign_datagrams;
      return;
    }
    // 对端地址变了（NAT 重新绑定）：按数据报里的票据确认过身份，跟着改目标地址。
    // 不改的后果是"对端换映射之后我们一直往回不去的旧地址发包"，直到会话超时。
    if (from.valid() && from != peer_) {
      peer_ = from;
    }
    stats_.bytes_received += size;

    const std::uint32_t ack = wire::ReadU32(rx_.data() + 12);
    const std::uint32_t ack_bits = wire::ReadU32(rx_.data() + 16);
    HandleAck(now_ms, ack, ack_bits);

    const std::uint32_t seq = wire::ReadU32(rx_.data() + 8);
    const std::uint8_t* payload = rx_.data() + kUdpStreamHeaderBytes;
    const std::size_t payload_size = size - kUdpStreamHeaderBytes;

    // 纯确认包（没有载荷）**不占序号**（NYCD-158 的根因修复）。
    //
    // 发包侧用 `SendDatagram(nullptr, 0, now)` 发确认，seq 字段走的是缺省 0。接收侧以前不看
    // 载荷长度就按 seq 记，于是一条**确认包**被当成"seq 0 的空片"：recv_next_ 直接从 0 跳到 1，
    // 而对端真正的第一片（seq 0）随后到达时被判成重复丢掉 —— 这条流从此少了一个片，
    // 字节流整体错位，而且**不报错**（TLS 上表现为握手解不出来，或者等一个永远不来的片）。
    // 触发条件很具体：一端在发出自己的第一片**之前**先发过一条确认（回显、心跳、ACK 都会），
    // 另一方随后才发数据。这正是"第一次点击 / 第一帧永远到不了"的形状。
    //
    // 只改接收侧、不改线上格式：零载荷的片本来就不可能是字节流的一部分，忽略它对两端都安全
    // （老版本发出的确认包同样是零载荷 + seq 0）。
    if (payload_size == 0) {
      return;
    }

    if (seq == recv_next_) {
      DeliverInOrder(payload, payload_size);
      ack_pending_ = true;
      // 空洞之后攒着的片：能连续交付就一次交完（否则乱序恢复会被"每次只推一片"拖成 O(n²)）。
      for (auto it = ooo_.find(recv_next_); it != ooo_.end(); it = ooo_.find(recv_next_)) {
        DeliverInOrder(it->second.data(), it->second.size());
        ooo_.erase(it);
      }
    } else if (SeqGreater(seq, recv_next_)) {
      if (ooo_.size() < config_.rx_window_segments && ooo_.find(seq) == ooo_.end()) {
        ooo_.emplace(seq, std::vector<std::uint8_t>(payload, payload + payload_size));
        ++stats_.out_of_order_buffered;
      }
      // 重复片与"窗口满"都只更新确认位图：让对端知道我们现在缺哪一片。
      ack_pending_ = true;
    } else {
      // 已经交付过的片：重复确认。**不**丢 ack_pending_ —— 对端可能只是丢了一个确认，
      // 我们在下一次把它带出去。
      ++stats_.duplicates_dropped;
      ack_pending_ = true;
    }
  }

  static bool SeqGreater(std::uint32_t a, std::uint32_t b) { return static_cast<std::int32_t>(a - b) > 0; }

  void DeliverInOrder(const std::uint8_t* data, std::size_t size) {
    rx_bytes_.insert(rx_bytes_.end(), data, data + size);
    ++recv_next_;
  }

  void HandleAck(std::uint32_t now_ms, std::uint32_t ack, std::uint32_t ack_bits) {
    if (inflight_.empty()) {
      last_peer_ack_ = ack;
      return;
    }
    std::uint32_t newly_acked = 0;
    // 累计确认：ack 之前的片一律确认（含重传成功的）。
    for (auto it = inflight_.begin(); it != inflight_.end();) {
      if (SeqGreater(ack, it->first)) {  // seq < ack
        if (!it->second.acked) {
          ++newly_acked;
        }
        it = inflight_.erase(it);
        continue;
      }
      ++it;
    }
    // SACK 位图：bit i 对应 ack+1+i。这里只标"已确认"，**不**立刻释放 ——
    // 释放只能从队首连续进行，否则 send_base_ 会跳过一个还缺着的洞。
    for (std::uint32_t bit = 0; bit < 32; ++bit) {
      if ((ack_bits & (1u << bit)) == 0) {
        continue;
      }
      auto it = inflight_.find(ack + 1 + bit);
      if (it != inflight_.end() && !it->second.acked) {
        it->second.acked = true;
        ++newly_acked;
      }
    }
    while (!inflight_.empty() && inflight_.begin()->second.acked) {
      send_base_ = inflight_.begin()->first + 1;
      inflight_.erase(inflight_.begin());
    }
    if (inflight_.empty()) {
      send_base_ = next_seq_;
    }

    if (newly_acked > 0 || SeqGreater(ack, last_peer_ack_)) {
      last_peer_ack_ = ack;
      duplicate_acks_ = 0;
      // 有进展就把退避收回来：否则一次抖动之后整条会话都用放大过的 RTO。
      rto_ms_ = config_.rto_ms == 0 ? 200 : config_.rto_ms;
      for (std::uint32_t index = 0; index < newly_acked; ++index) {
        GrowWindow();
      }
      return;
    }
    // 没有任何进展的重复确认：三个就快速重传队首（不必等 RTO 到期）。
    ++duplicate_acks_;
    if (duplicate_acks_ == kFastRetransmitDupAcks && !inflight_.empty()) {
      ++stats_.fast_retransmits;
      RetransmitOldest(now_ms, 1);
    }
  }

  void GrowWindow() {
    if (cwnd_ < ssthresh_) {
      cwnd_ += 1.0;  // 慢启动：每个确认 +1 片
    } else {
      cwnd_ += 1.0 / cwnd_;  // 拥塞避免
    }
    cwnd_ = std::min(cwnd_, kMaxCwnd);
  }

  void SendAckIfPending(std::uint32_t now_ms) {
    if (!ack_pending_) {
      return;
    }
    SendDatagram(nullptr, 0, now_ms);
    ack_pending_ = false;
  }

  void MaybeRetransmit(std::uint32_t now_ms) {
    if (inflight_.empty()) {
      return;
    }
    const SentSegment& oldest = inflight_.begin()->second;
    if (now_ms - oldest.last_sent_ms < rto_ms_) {
      return;
    }
    ++stats_.rto_fires;
    // 超时 = 严重拥塞：窗口降到 1 片、阈值减半（TCP Reno 同口径），并把 RTO 指数退避。
    ssthresh_ = std::max(cwnd_ / 2.0, 2.0);
    cwnd_ = 1.0;
    RetransmitOldest(now_ms, 1);
    rto_ms_ = std::min(rto_ms_ * 2, config_.max_rto_ms);
  }

  void RetransmitOldest(std::uint32_t now_ms, std::uint32_t count) {
    std::uint32_t sent = 0;
    for (auto& entry : inflight_) {
      if (sent >= count) {
        break;
      }
      if (entry.second.acked) {
        continue;
      }
      SendDatagram(entry.second.data.data(), entry.second.data.size(), now_ms, entry.first);
      entry.second.last_sent_ms = now_ms;
      ++stats_.segments_retransmitted;
      ++sent;
    }
  }

  void SendNewSegments(std::uint32_t now_ms) {
    CompactTxBuffer();
    std::uint32_t sent = 0;
    while (sent < kMaxSegmentsPerSend) {
      const std::size_t available = tx_buffer_.size() - tx_offset_;
      if (available == 0) {
        return;
      }
      // 窗口以"未确认片数"计：SACK 里标了 acked 的片仍然占着序号但已经确认过，
      // 所以按**未确认**的片数限流，避免把窗口浪费在等对方重组的空洞上。
      std::size_t unacked = 0;
      for (const auto& entry : inflight_) {
        if (!entry.second.acked) {
          ++unacked;
        }
      }
      if (static_cast<double>(unacked) >= cwnd_) {
        return;
      }
      const std::size_t size = std::min(payload_per_segment_, available);
      const std::uint32_t seq = next_seq_++;
      SentSegment segment;
      segment.data.assign(tx_buffer_.begin() + static_cast<std::ptrdiff_t>(tx_offset_),
                          tx_buffer_.begin() + static_cast<std::ptrdiff_t>(tx_offset_ + size));
      segment.last_sent_ms = now_ms;
      tx_offset_ += size;
      SendDatagram(segment.data.data(), segment.data.size(), now_ms, seq);
      inflight_.emplace(seq, std::move(segment));
      ++sent;
    }
  }

  // 发一条数据报：头 20 字节 + 可选载荷。payload 为空 = 纯确认。
  void SendDatagram(const std::uint8_t* payload, std::size_t size, std::uint32_t /*now_ms*/,
                    std::uint32_t seq = 0) {
    std::vector<std::uint8_t> datagram(kUdpStreamHeaderBytes + size);
    EncodeUdpStreamHeader(ticket_, seq, recv_next_, BuildAckBits(), datagram.data());
    if (size > 0) {
      std::memcpy(datagram.data() + kUdpStreamHeaderBytes, payload, size);
    }
    const Status status = socket_->SendTo(peer_, MakeSpan(datagram.data(), datagram.size()));
    if (status == Status::Ok) {
      ++stats_.segments_sent;
      stats_.bytes_sent += datagram.size();
    }
    // Busy/IoError 都不在这里判死：UDP 没有"链路断开"，丢的片由重传负责。
    // 也不在这里更新 last_peer_ack_（那是 HandleAck 的状态）。
  }

  // 位图：bit i = "我已收到 ack+1+i"。
  std::uint32_t BuildAckBits() const {
    std::uint32_t bits = 0;
    for (std::uint32_t index = 0; index < 32; ++index) {
      const std::uint32_t seq = recv_next_ + 1 + index;
      if (ooo_.find(seq) != ooo_.end()) {
        bits |= (1u << index);
      }
    }
    return bits;
  }

  std::unique_ptr<UdpSocket> socket_;
  UdpAddress peer_;
  std::uint64_t ticket_;
  UdpStreamConfig config_;
  Clock& clock_;
  bool closed_{false};
  std::uint32_t recv_timeout_ms_{5000};
  std::uint32_t send_timeout_ms_{5000};
  std::size_t payload_per_segment_{1};
  std::vector<std::uint8_t> rx_;

  // 发送侧
  std::vector<std::uint8_t> tx_buffer_;
  std::size_t tx_offset_{0};
  std::map<std::uint32_t, SentSegment> inflight_;
  std::uint32_t next_seq_{0};
  std::uint32_t send_base_{0};
  std::uint32_t last_peer_ack_{0};
  std::uint32_t duplicate_acks_{0};
  double cwnd_{kInitialCwnd};
  double ssthresh_{kInitialSsthresh};
  std::uint32_t rto_ms_{200};

  // 接收侧
  std::uint32_t recv_next_{0};
  std::map<std::uint32_t, std::vector<std::uint8_t>> ooo_;
  std::deque<std::uint8_t> rx_bytes_;
  bool ack_pending_{false};

  UdpStreamStats stats_{};
};

}  // namespace

void EncodeUdpStreamHeader(std::uint64_t ticket, std::uint32_t seq, std::uint32_t ack,
                           std::uint32_t ack_bits, std::uint8_t out[kUdpStreamHeaderBytes]) {
  if (out == nullptr) {
    return;
  }
  wire::WriteU64(out, ticket);
  wire::WriteU32(out + 8, seq);
  wire::WriteU32(out + 12, ack);
  wire::WriteU32(out + 16, ack_bits);
}

std::unique_ptr<UdpStreamSocket> MakeUdpStreamSocket(std::unique_ptr<UdpSocket> socket,
                                                     const UdpAddress& peer, std::uint64_t ticket,
                                                     const UdpStreamConfig& config, Clock& clock) {
  if (socket == nullptr) {
    return nullptr;
  }
  return std::unique_ptr<UdpStreamSocket>(
      new UdpStreamImpl(std::move(socket), peer, ticket, config, clock));
}

}  // namespace transport
}  // namespace nycdesk
