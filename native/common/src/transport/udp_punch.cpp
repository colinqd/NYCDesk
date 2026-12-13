// 打洞状态机与 STUN 映射探测的唯一实现（见 udp_punch.hpp 的设计说明）。

#include "nycdesk/transport/udp_punch.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

#include "be_wire.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/random.hpp"

namespace nycdesk {
namespace transport {
namespace {

// 探测报文：'N''Y''C''P' | version | kind | token(2) | ticket(8)
//
// token 原来是 reserved（永远是 0，NYCD-147）。NYCD-158 把它用起来：probe 带本轮 token，
// ack **原样回带**收到的 token。这一来一往就是一条真实的**对端 RTT 样本** —— 而可靠流的
// 初始 RTO 必须由它推（见 DeriveInitialRtoMs：定值 200ms 在 300ms 单向的链路上会让每一片
// 都被当成丢包）。on-wire 兼容性：老实现对这两个字节是"读到不看"，新实现发出去的非 0 值
// 对老实现无影响；只有两端都是新实现时才产生 RTT 样本。
// 格式本身（长度/版本/kind/编解码）在 udp_punch_wire.hpp：可靠流也要认这几个字节。
constexpr std::uint8_t kPunchMagic[4] = {'N', 'Y', 'C', 'P'};
// 记住最近多少轮的 token → 发送时刻（RTT 样本用）。64 轮 × 150ms ≈ 9.6s，够覆盖 3 秒预算。
constexpr std::size_t kTokenHistory = 64;
constexpr std::uint32_t kMaxDatagramsPerStep = 32;

// 一个候选地址的**双向证据**（见头文件「双向成立」那一段）：两个计数按地址分开记，
// 不是一个全局布尔 —— 全局布尔会把"探测来自 A、ack 来自 B"拼成一次假成功。
struct Hop {
  UdpAddress addr;
  std::uint32_t probes_received{0};
  std::uint32_t acks_received{0};
};

class PuncherImpl final : public UdpPuncher {
 public:
  PuncherImpl(std::unique_ptr<UdpSocket> socket, PunchPeer peer, std::uint64_t ticket,
              const PunchConfig& config, Clock& clock)
      : socket_(std::move(socket)), peer_(peer), ticket_(ticket), config_(config), clock_(clock) {
    buffer_.resize(1500);
    deadline_ms_ = NowMs() + config_.timeout_ms;
    if (peer_.observed.valid()) {
      hops_.push_back(Hop{peer_.observed});
    }
    if (peer_.local.valid() && peer_.local != peer_.observed) {
      hops_.push_back(Hop{peer_.local});
    }
    // 判死优先于任何发包：两端都是端口相关型 NAT 时，对端看到的端口与它发包用的映射
    // 必然不同，打洞概率为零 —— 再打 3 秒只会把回退推后 3 秒。
    if (config_.local_mapping == protocol::NatMapping::AddressPortDependent &&
        peer_.mapping == protocol::NatMapping::AddressPortDependent) {
      Fail(PunchFailure::kSymmetricToSymmetric);
    } else if (!peer_.supports) {
      Fail(PunchFailure::kPeerUnsupported);
    } else if (hops_.empty()) {
      Fail(PunchFailure::kNoPeerAddress);
    }
  }

  PunchState Step(std::uint32_t wait_ms) override {
    if (state_ != PunchState::kProbing) {
      return state_;
    }
    const std::uint32_t now = NowMs();
    if (static_cast<std::int32_t>(now - deadline_ms_) >= 0) {
      Fail(PunchFailure::kTimeout);
      return state_;
    }
    for (std::uint32_t index = 0; index < kMaxDatagramsPerStep; ++index) {
      UdpAddress from;
      std::size_t got = 0;
      const Status status =
          socket_->RecvFrom(buffer_.data(), buffer_.size(), &got, &from, index == 0 ? wait_ms : 0);
      if (status != Status::Ok) {
        break;
      }
      HandleDatagram(got, from, now);
      if (state_ == PunchState::kPunched) {
        return state_;
      }
    }
    if (last_probe_ms_ == 0 || now - last_probe_ms_ >= config_.probe_interval_ms) {
      SendProbes(now);
    }
    // 双向成立：**同一个地址**发过探测给我们，我们也收到过它至少 kAcksForPunched 条 ack。
    // 只用这个地址：它就是接下来整段字节的目的地，没回过我们的地址不许交出去。
    if (const Hop* usable = UsableHop()) {
      punched_peer_ = usable->addr;
      state_ = PunchState::kPunched;
    }
    return state_;
  }

  PunchFailure failure() const override { return failure_; }

  std::string reason() const override {
    if (state_ == PunchState::kPunched) {
      char text[160];
      std::snprintf(text, sizeof(text), "打洞成功 peer=%s rounds=%u probe_tx=%u probe_rx=%u ack_rx=%u",
                    UdpAddressText(punched_peer_).c_str(), rounds_, stats_.probes_sent,
                    stats_.probes_received, stats_.acks_received);
      return text;
    }
    if (state_ == PunchState::kFailed) {
      return failure_reason_;
    }
    return "打洞进行中";
  }

  PunchStats stats() const override { return stats_; }

  std::vector<UdpAddress> targets() const override {
    std::vector<UdpAddress> out;
    out.reserve(hops_.size());
    for (const Hop& hop : hops_) {
      out.push_back(hop.addr);
    }
    return out;
  }

  std::unique_ptr<UdpStreamSocket> TakeStream(const UdpStreamConfig& config) override {
    if (state_ != PunchState::kPunched || socket_ == nullptr) {
      return nullptr;
    }
    // 可靠流的初始 RTO 由**这条路径自己量到的 RTT** 推（NYCD-158 裁决 1）。
    // 放在这里而不是各调用点：打洞是唯一知道 RTT 的一层，调用方再抄一遍就成了第二份事实源。
    UdpStreamConfig derived = config;
    derived.rto_ms = DeriveInitialRtoMs(stats_.rtt_ms);
    return MakeUdpStreamSocket(std::move(socket_), punched_peer_, ticket_, derived, clock_);
  }

 private:
  std::uint32_t NowMs() const { return static_cast<std::uint32_t>(clock_.NowUs() / 1000u); }

  Hop* FindHop(const UdpAddress& addr) {
    for (Hop& hop : hops_) {
      if (hop.addr == addr) {
        return &hop;
      }
    }
    return nullptr;
  }

  // 第一个"两向都成立"的地址；没有就返回 nullptr（继续打，别拿半条证据就宣布成功）。
  const Hop* UsableHop() const {
    for (const Hop& hop : hops_) {
      if (hop.probes_received > 0 && hop.acks_received >= kAcksForPunched) {
        return &hop;
      }
    }
    return nullptr;
  }

  void SendProbes(std::uint32_t now) {
    last_probe_ms_ = now == 0 ? 1 : now;  // 0 是"还没发过"的哨兵，撞上就挪一毫秒
    token_ = static_cast<std::uint16_t>(rounds_ + 1);
    const std::size_t slot = token_ % kTokenHistory;
    token_sent_ms_[slot] = last_probe_ms_;
    token_valid_[slot] = true;
    for (const Hop& hop : hops_) {
      SendPunchDatagram(hop.addr, kPunchKindProbe, token_);
      ++stats_.probes_sent;
    }
    ++rounds_;
  }

  void SendPunchDatagram(const UdpAddress& to, std::uint8_t kind, std::uint16_t token) {
    std::uint8_t datagram[kPunchDatagramBytes] = {0};
    EncodePunchDatagram(kind, token, ticket_, datagram);
    socket_->SendTo(to, MakeSpan(datagram, sizeof(datagram)));
  }

  // 一条 RTT 样本：token 对得上我们 **这一轮** 才记（历史里更早的同位 token 会被覆盖）。
  void NoteRttSample(std::uint16_t token, std::uint32_t now) {
    const std::size_t slot = token % kTokenHistory;
    if (!token_valid_[slot] || now < token_sent_ms_[slot]) {
      return;
    }
    const std::uint32_t sample = now - token_sent_ms_[slot];
    ++stats_.rtt_samples;
    // EWMA（与 TCP 的 srtt 同口径，1/8 权重）：单次尖峰不该改写下一条流的初值。
    stats_.rtt_ms = stats_.rtt_ms == 0 ? sample : (stats_.rtt_ms * 7u + sample) / 8u;
  }

  void HandleDatagram(std::size_t size, const UdpAddress& from, std::uint32_t now) {
    PunchDatagram datagram;
    if (!DecodePunchDatagram(buffer_.data(), size, &datagram) || datagram.ticket != ticket_) {
      // 别的会话的探测、扫描器、上一次打洞的残留：票不对就一律丢弃。
      ++stats_.datagrams_dropped;
      return;
    }
    if (datagram.kind == kPunchKindProbe) {
      ++stats_.probes_received;
      // 来自意料之外的地址（对端是对称型 NAT）：把它加进目标 —— 这条路径已经由对端
      // 主动建立，是唯一能回得去的路。不加的后果是"我们收到了探测却永远回不去"。
      if (from.valid() && FindHop(from) == nullptr && hops_.size() < config_.max_targets) {
        hops_.push_back(Hop{from});
        ++stats_.peer_reflexive_targets;
      }
      if (Hop* hop = FindHop(from)) {
        ++hop->probes_received;
      }
      // ack 回带 probe 的 token：对端据此得到一条真实 RTT 样本（见 NoteRttSample）。
      SendPunchDatagram(from, kPunchKindAck, datagram.token);
      ++stats_.acks_sent;
      return;
    }
    if (datagram.kind == kPunchKindAck) {
      ++stats_.acks_received;
      NoteRttSample(datagram.token, now);
      // ack 也必须来自我们对得上的地址，否则"打向某个空闲端口得到 ICMP/杂包"会被当成成功。
      if (Hop* hop = FindHop(from)) {
        ++hop->acks_received;
      }
    }
  }

  void Fail(PunchFailure failure) {
    state_ = PunchState::kFailed;
    failure_ = failure;
    // 四种"确定打不通"的原因各有一句固定的话，只有超时需要带上诊断数字。
    // 合并成一条 switch + 一处 snprintf：五个分支各写一次 snprintf 只是把同一行抄五遍。
    const char* fixed = nullptr;
    switch (failure) {
      case PunchFailure::kPeerUnsupported:
        fixed = "对端不支持 UDP 打洞（supports=false）：直接走回退路径";
        break;
      case PunchFailure::kNoPeerAddress:
        fixed = "对端没有可用地址（srflx 与本机端口都为空）：对端多半没有 STUN 结果，走回退路径";
        break;
      case PunchFailure::kSymmetricToSymmetric:
        fixed = "两端都是端口相关型 NAT（对称型）：对端看到的端口与它发包用的映射必然不同，"
                "打洞无解，直接走中继";
        break;
      default:
        break;
    }
    if (fixed != nullptr) {
      failure_reason_ = fixed;
      return;
    }
    char text[256];
    std::snprintf(text, sizeof(text),
                  "打洞超时 %ums：%u 轮探测、目标 %zu 个、收到 %u 个探测 / %u 个 ack —— "
                  "两侧之外的路径被 NAT 过滤掉了",
                  config_.timeout_ms, rounds_, hops_.size(), stats_.probes_received,
                  stats_.acks_received);
    failure_reason_ = text;
  }

  std::unique_ptr<UdpSocket> socket_;
  PunchPeer peer_;
  std::uint64_t ticket_;
  PunchConfig config_;
  Clock& clock_;
  std::vector<std::uint8_t> buffer_;
  std::vector<Hop> hops_;

  PunchState state_{PunchState::kProbing};
  PunchFailure failure_{PunchFailure::kNone};
  std::string failure_reason_;
  UdpAddress punched_peer_;
  std::uint32_t deadline_ms_{0};
  std::uint32_t last_probe_ms_{0};
  std::uint32_t rounds_{0};
  std::uint16_t token_{0};
  std::array<std::uint32_t, kTokenHistory> token_sent_ms_{};
  std::array<bool, kTokenHistory> token_valid_{};
  PunchStats stats_{};
};

// 发一条 Binding Request 并等回包；成功时写入映射地址与 OTHER-ADDRESS。
//
// cancel 在收包循环里查（粒度 = 一次 20 ms 的切片）：STUN 探测是被控端打洞线程里最长
// 一段"什么都还没开始"的等待，取消要是在这里被忽略，另一条腿赢了之后还要再陪它等满。
bool QueryStun(UdpSocket& socket, const UdpAddress& target, std::uint32_t timeout_ms, Clock& clock,
               StunBindingResult* out, std::string* detail, const std::atomic<bool>* cancel) {
  std::uint8_t transaction[kStunTransactionIdBytes] = {0};
  if (!IsOk(crypto::RandomBytes(transaction, sizeof(transaction)))) {
    *detail = "随机源不可用（无法生成 STUN 事务 ID）";
    return false;
  }
  std::vector<std::uint8_t> request;
  BuildBindingRequest(transaction, &request);
  if (socket.SendTo(target, MakeSpan(request.data(), request.size())) != Status::Ok) {
    *detail = "STUN 请求发不出去（" + UdpAddressText(target) + "）";
    return false;
  }
  const std::uint64_t deadline_us = clock.NowUs() + static_cast<std::uint64_t>(timeout_ms) * 1000u;
  std::vector<std::uint8_t> buffer(1500);
  while (clock.NowUs() < deadline_us) {
    if (cancel != nullptr && cancel->load()) {
      *detail = "打洞已取消（另一条腿先成）";
      return false;
    }
    UdpAddress from;
    std::size_t got = 0;
    const std::uint32_t remaining_ms =
        static_cast<std::uint32_t>((deadline_us - clock.NowUs()) / 1000u);
    const Status status = socket.RecvFrom(buffer.data(), buffer.size(), &got, &from,
                                          std::min<std::uint32_t>(remaining_ms, 20));
    if (status != Status::Ok) {
      continue;  // 空轮询：时间由 clock 推进（测试里是 FakeClock，生产里是真实等待）
    }
    StunBindingResult result;
    if (!ParseBindingResponse(MakeSpan(buffer.data(), got), &result)) {
      continue;  // 不是一条可用的 Binding Success
    }
    // 事务 ID 必须逐字节对上：打洞阶段会连着问两个目标，第一个目标迟到的回包若被当成
    // 第二个目标的答案，两次映射就成了同一个值 —— 端口相关型 NAT 会被误判成锥型。
    if (std::memcmp(result.transaction_id, transaction, kStunTransactionIdBytes) != 0) {
      continue;
    }
    *out = result;
    return true;
  }
  *detail = "STUN 无回包（" + UdpAddressText(target) + "）：未开端口/被防火墙拦/地址写错";
  return false;
}

}  // namespace

const char* PunchFailureText(PunchFailure failure) noexcept {
  switch (failure) {
    case PunchFailure::kNone:
      return "None";
    case PunchFailure::kPeerUnsupported:
      return "PeerUnsupported";
    case PunchFailure::kNoPeerAddress:
      return "NoPeerAddress";
    case PunchFailure::kSymmetricToSymmetric:
      return "SymmetricToSymmetric";
    case PunchFailure::kTimeout:
      return "Timeout";
  }
  return "Unknown";
}

void EncodePunchDatagram(std::uint8_t kind, std::uint16_t token, std::uint64_t ticket,
                         std::uint8_t out[kPunchDatagramBytes]) {
  if (out == nullptr) {
    return;
  }
  std::memcpy(out, kPunchMagic, sizeof(kPunchMagic));
  out[4] = kPunchVersion;
  out[5] = kind;
  wire::WriteU16(out + 6, token);
  wire::WriteU64(out + 8, ticket);
}

bool DecodePunchDatagram(const std::uint8_t* data, std::size_t size, PunchDatagram* out) {
  if (data == nullptr || out == nullptr || size != kPunchDatagramBytes) {
    return false;
  }
  if (std::memcmp(data, kPunchMagic, sizeof(kPunchMagic)) != 0 || data[4] != kPunchVersion) {
    return false;
  }
  out->kind = data[5];
  out->token = wire::ReadU16(data + 6);
  out->ticket = wire::ReadU64(data + 8);
  return true;
}

std::unique_ptr<UdpPuncher> MakeUdpPuncher(std::unique_ptr<UdpSocket> socket, PunchPeer peer,
                                           std::uint64_t ticket, const PunchConfig& config,
                                           Clock& clock) {
  if (socket == nullptr) {
    return nullptr;
  }
  return std::unique_ptr<UdpPuncher>(
      new PuncherImpl(std::move(socket), peer, ticket, config, clock));
}

PunchState RunPunch(UdpPuncher* puncher, Clock& clock, std::uint32_t max_steps,
                    const std::atomic<bool>* cancel) {
  if (puncher == nullptr) {
    return PunchState::kFailed;
  }
  // 步数上限是防守：状态机自己按 clock 判超时（生产时钟一定在走）。唯一的例外是
  // 忘了推进的 FakeClock —— 那时候宁可停下来返回"仍在探测"，也不要在这个循环里空转。
  for (std::uint32_t step = 0; step < max_steps; ++step) {
    // 取消**不算失败**：返回当前的真实状态（通常是 kProbing），调用方据此知道
    // "这一局没打完"，而不是把一次主动放手记成一次网络故障。
    if (cancel != nullptr && cancel->load()) {
      return puncher->Step(0);
    }
    const PunchState state = puncher->Step(20);
    if (state != PunchState::kProbing) {
      return state;
    }
    if (clock.NowUs() > 0 && puncher->stats().probes_sent == 0) {
      continue;
    }
  }
  return puncher->Step(0);
}

MappingProbe ProbeReflexiveAddress(UdpSocket& socket, const UdpAddress& stun_server,
                                   std::uint32_t timeout_ms, Clock& clock,
                                   const std::atomic<bool>* cancel) {
  MappingProbe probe;
  if (!stun_server.valid()) {
    probe.detail = "未配置 STUN 服务器地址（信令侧 --stun-addr 没开或客户端没配置）";
    return probe;
  }
  StunBindingResult first;
  std::string detail;
  if (!QueryStun(socket, stun_server, timeout_ms, clock, &first, &detail, cancel)) {
    probe.detail = detail;
    return probe;
  }
  probe.ok = true;
  std::snprintf(probe.mapped.host, sizeof(probe.mapped.host), "%s", first.mapped_host);
  probe.mapped.port = first.mapped_port;

  // 第二个目标：服务端给的 OTHER-ADDRESS，没有就用同 IP 的 port+1（本仓库的服务端
  // 就是按"主端口 +1"绑定的，见 internal/stun/server.go）。
  UdpAddress second;
  if (first.other_port != 0) {
    std::snprintf(second.host, sizeof(second.host), "%s", first.other_host);
    second.port = first.other_port;
  } else {
    std::snprintf(second.host, sizeof(second.host), "%s", stun_server.host);
    second.port = static_cast<std::uint16_t>(stun_server.port + 1);
  }
  // 两次探测之间再看一眼：第一个目标成功了不代表这一局还有意义。
  if (cancel != nullptr && cancel->load()) {
    probe.ok = true;
    probe.mapping = protocol::NatMapping::Unknown;
    probe.detail = "第一个映射已拿到，但打洞已取消（另一条腿先成）";
    return probe;
  }
  StunBindingResult again;
  if (!QueryStun(socket, second, timeout_ms, clock, &again, &detail, cancel)) {
    probe.mapping = protocol::NatMapping::Unknown;
    probe.detail = "第一次映射已拿到，但第二目标无回包（映射行为 Unknown）：" + detail;
    return probe;
  }
  const bool same_host = std::strcmp(first.mapped_host, again.mapped_host) == 0;
  probe.mapping = (same_host && first.mapped_port == again.mapped_port)
                      ? protocol::NatMapping::EndpointIndependent
                      : protocol::NatMapping::AddressPortDependent;
  probe.detail = std::string("srflx=") + UdpAddressText(probe.mapped) +
                 " second_target=" + UdpAddressText(second) + " mapping=" +
                 std::string(protocol::NatMappingName(probe.mapping));
  return probe;
}

}  // namespace transport
}  // namespace nycdesk
