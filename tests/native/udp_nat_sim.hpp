// 用户态 NAT 替身：在同一台机器上让两端"隔着 NAT"打洞，不需要互联网、不需要 sleep、可确定性重放。
//
// 为什么必须是"用户态 NAT"而不是"两个 loopback socket"：
//   1. 两个 loopback socket 直接互通 —— 打洞永远成功，红不出来。要红，必须有中间设备
//      按映射规则**丢弃**入站包；
//   2. 真 NAT（或 netem）无法在 CI 里复现"对称型分配新端口"这一件事，而它正是本任务
//      最难的那一半；
//   3. 时间必须由 FakeClock 推进：3 秒打洞预算、RTO 退避都要能在毫秒级确定性跑完。
//
// 建模的两种 NAT（RFC 4787 的术语）：
//   * Cone（端点无关映射 + 端点无关过滤）：一个内网端口只分配**一个**外网端口，
//     任何来源都能打进这个外网端口。这是最容易打洞的一类。
//   * Symmetric（端点相关映射）：**每个目标地址**分配一个不同的外网端口，且只允许
//     该目标打回来。所以"服务器看到的端口"与"我们对端发包时用的端口"必然不同 ——
//     两端都是它时打洞无解。
//   * Blocked：映射照旧、但入站一律丢（模拟严格防火墙/运营商级过滤）。用它能干净地
//     复现"打洞 3 秒超时"这一条，而不必依赖 NAT 类型判定。
//
// 丢包与乱序只发生在**投递路径**上（与真实网络同一位置），由 VirtualNet 的种子 RNG 决定，
// 所以同一个种子跑出来的红/绿一模一样。

#ifndef NYCDESK_TESTS_UDP_NAT_SIM_HPP_
#define NYCDESK_TESTS_UDP_NAT_SIM_HPP_

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/transport/udp_socket.hpp"

namespace nycdesk {
namespace test {

using transport::UdpAddress;
using transport::UdpSocket;

enum class NatKind {
  kCone = 0,
  kSymmetric = 1,
  kBlocked = 2,
};

inline const char* NatKindName(NatKind kind) {
  switch (kind) {
    case NatKind::kCone:
      return "cone";
    case NatKind::kSymmetric:
      return "symmetric";
    case NatKind::kBlocked:
      return "blocked";
  }
  return "unknown";
}

class VirtualNet;

// 一条在飞的数据报。
struct Packet {
  UdpAddress from;
  UdpAddress to;
  std::vector<std::uint8_t> data;
  std::uint64_t deliver_at_ms{0};
  std::uint64_t order{0};
};

// 内网端点（"客户端机器"）：拥有一个内网地址，出站经它所属的 NAT。
class SimEndpoint {
 public:
  UdpAddress internal;
  std::deque<Packet> inbox;
  std::uint64_t received{0};
};

// 一台 NAT：内网映射表 + 外网地址。
class SimNat {
 public:
  SimNat(VirtualNet* net, NatKind kind, std::uint32_t index);

  UdpAddress external(uint16_t mapped_port) const;

  // 出站：返回该数据报出 NAT 后的**来源地址**（对端看到的地址）。
  UdpAddress TranslateOutbound(const UdpAddress& inner, const UdpAddress& destination);

  // 入站：这个外网端口 + 这个来源是否被允许；允许时给出内网端口。
  bool AllowInbound(std::uint16_t mapped_port, const UdpAddress& source, std::uint16_t* inner_port) const;

  NatKind kind() const { return kind_; }
  std::uint32_t index() const { return index_; }

 private:
  struct Mapping {
    std::uint16_t inner_port{0};
    UdpAddress destination;  // 仅 symmetric 使用
  };

  VirtualNet* net_;
  NatKind kind_;
  std::uint32_t index_;
  // external_port -> mapping
  std::map<std::uint16_t, Mapping> mappings_;
  std::uint16_t next_port_{40000};
};

class VirtualNet {
 public:
  explicit VirtualNet(FakeClock& clock) : clock_(clock) {}

  // 创建一个直接挂在公网上的端点（STUN 服务器用它）。addr 形如 "198.51.100.1:3478"。
  UdpAddress AddPublicEndpoint(const char* host, std::uint16_t port);

  // 创建一台 NAT，返回它的句柄（内网端点的父节点）。
  SimNat* AddNat(NatKind kind);

  // 在 nat 后面创建一台"机器"，并得到一个绑定到该内网地址的 UDP socket。
  std::unique_ptr<UdpSocket> AddHostSocket(SimNat* nat, const char* label);

  // 投递所有到期的数据报（由 socket 的 RecvFrom 在空轮询时调用）。
  void Pump();

  // 丢包与乱序（只作用于已排队但尚未投递的包）。
  void SetLoss(double ratio, std::uint64_t seed);
  void SetReorderMs(std::uint32_t max_delay_ms);
  // 固定**单向**延迟（每条数据报都晚这么多才可投递）。
  //
  // 为什么要有它：SetReorderMs 是"0..max 的随机抖动"，它能把包打乱，却表达不了
  // "这段链路每一跳都是 300ms" —— 而用户现场的 894ms 正是这种**确定的、按跳累积的**
  // 成本（手机→美东→家宽）。延迟成本是这一条判据的被测量，所以它必须能被设成常数。
  void SetBaseDelayMs(std::uint32_t base_ms);
  // 让"公网 STUN 服务端"（AddPublicEndpoint 建的那些）对 Binding Request 立刻回一条
  // Success Response，XOR-MAPPED-ADDRESS 填**发送方被 NAT 翻译后**的地址。
  //
  // 为什么替身里必须有这一条：打洞接线的第一步是"问 STUN 我是谁"，而 PunchEndpoint.observed
  // 是打洞的唯一可达目标。没有应答方，接线用例就只能跳过 STUN、手填一个映射 ——
  // 那等于把被验证的"STUN → 端点"这一段短路掉。应答走的是真 ParseBindingResponse。
  void EnableStunResponder(bool enabled);
  // 往返延迟是否也加 base_delay（默认加，与真实链路一致）。
  void SetStunReplyDelay(bool delayed);

  // 统计（证据用）。
  std::uint64_t delivered() const { return delivered_; }
  std::uint64_t dropped() const { return dropped_; }
  std::uint64_t reordered() const { return reordered_; }

  // 投递一条数据报到某个端点（内部入口，SimEndpoint::SendTo 调）。
  void Deliver(const UdpAddress& from, const UdpAddress& to, const std::uint8_t* data, std::size_t size);

  FakeClock& clock() { return clock_; }
  std::uint64_t now_ms() const { return clock_.NowUs() / 1000u; }

  SimEndpoint* FindEndpoint(const UdpAddress& address);
  // 按内网地址 "10.0.<i>.2" 反查 NAT（i 从 1 起，与 AddNat 的顺序一致）。
  SimNat* NatOfHost(const UdpAddress& internal);
  // 取一个 SimSocket 的内网地址（只对 SimSocket 有效；别的实现返回空地址）。
  UdpAddress AddressOf(const UdpSocket* socket) const;

 private:
  bool RollDrop();
  std::uint32_t RollDelayMs();

  FakeClock& clock_;
  std::vector<std::unique_ptr<SimNat>> nats_;
  std::vector<std::unique_ptr<SimEndpoint>> endpoints_;
  std::deque<Packet> inflight_;
  std::map<std::string, UdpAddress> public_endpoints_;
  std::mt19937_64 rng_{20261204ULL};
  double loss_{0.0};
  bool loss_enabled_{false};
  std::uint32_t reorder_ms_{0};
  std::uint32_t base_delay_ms_{0};
  bool stun_responder_{false};
  bool stun_reply_delay_{true};
  std::uint64_t order_{0};
  std::uint64_t delivered_{0};
  std::uint64_t dropped_{0};
  std::uint64_t reordered_{0};
};

namespace detail {

// RFC 5389 Binding Success Response 的最小拼装（只有 XOR-MAPPED-ADDRESS 一条属性）。
//
// 为什么连应答都要自己写：仓库里只有**解析**（stun.hpp 的 ParseBindingResponse），
// 服务端那一端在 Go 里。要在 C++ 用例里让"问 STUN 我是谁"真的走一遍线上字节，
// 就必须有一个会应答的东西，而这个替身自己就是答案 —— 它答错时 ParseBindingResponse
// 会解析失败，用例当场红（不是"假装探测过"）。
inline bool BuildStunBindingSuccess(const UdpAddress& /*server*/, const std::uint8_t* request,
                                    std::size_t request_size, const UdpAddress& mapped,
                                    std::uint8_t* out, std::size_t cap, std::size_t* wrote) {
  constexpr std::uint32_t kMagic = 0x2112A442u;
  if (request == nullptr || out == nullptr || wrote == nullptr || request_size < 20 || cap < 32) {
    return false;
  }
  if (!(request[4] == 0x21 && request[5] == 0x12 && request[6] == 0xA4 && request[7] == 0x42)) {
    return false;
  }
  unsigned a = 0;
  unsigned b = 0;
  unsigned c = 0;
  unsigned d = 0;
  if (std::sscanf(mapped.host, "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255u || b > 255u ||
      c > 255u || d > 255u) {
    return false;
  }
  const std::uint32_t address = (a << 24) | (b << 16) | (c << 8) | d;
  const std::uint16_t xport = static_cast<std::uint16_t>(mapped.port ^ 0x2112u);
  out[0] = 0x01;  // Binding Success Response
  out[1] = 0x01;
  out[2] = 0x00;  // length = 12（一条 XOR-MAPPED-ADDRESS）
  out[3] = 12;
  std::memcpy(out + 4, request + 4, 4);
  std::memcpy(out + 8, request + 8, 12);
  out[20] = 0x00;  // attribute type = XOR-MAPPED-ADDRESS
  out[21] = 0x20;
  out[22] = 0x00;  // attribute length = 8
  out[23] = 0x08;
  out[24] = 0x00;  // reserved
  out[25] = 0x01;  // family = IPv4
  out[26] = static_cast<std::uint8_t>(xport >> 8);
  out[27] = static_cast<std::uint8_t>(xport & 0xFF);
  const std::uint32_t xaddr = address ^ kMagic;
  out[28] = static_cast<std::uint8_t>((xaddr >> 24) & 0xFF);
  out[29] = static_cast<std::uint8_t>((xaddr >> 16) & 0xFF);
  out[30] = static_cast<std::uint8_t>((xaddr >> 8) & 0xFF);
  out[31] = static_cast<std::uint8_t>(xaddr & 0xFF);
  *wrote = 32;
  return true;
}

inline UdpAddress MakeAddress(const char* host, std::uint16_t port) {
  UdpAddress address;
  std::snprintf(address.host, sizeof(address.host), "%s", host);
  address.port = port;
  return address;
}

// 一个绑在 VirtualNet 上的 UDP socket。空轮询时推进 FakeClock —— 这正是真实
// "阻塞等到超时"的等价物，也是打洞/RTO 能在确定性测试里推进时间的原因。
class SimSocket final : public UdpSocket {
 public:
  SimSocket(VirtualNet* net, SimEndpoint* endpoint) : net_(net), endpoint_(endpoint) {}

  Status SendTo(const UdpAddress& to, ByteSpan payload) override {
    if (closed_) {
      return Status::IoError;
    }
    if (!to.valid()) {
      return Status::InvalidArgument;
    }
    net_->Deliver(endpoint_->internal, to, payload.data, payload.size);
    ++sent_;
    return Status::Ok;
  }

  Status RecvFrom(void* out, std::size_t cap, std::size_t* got, UdpAddress* from,
                  std::uint32_t timeout_ms) override {
    *got = 0;
    if (closed_) {
      return Status::IoError;
    }
    net_->Pump();
    if (!endpoint_->inbox.empty()) {
      Packet packet = std::move(endpoint_->inbox.front());
      endpoint_->inbox.pop_front();
      const std::size_t size = std::min(cap, packet.data.size());
      std::memcpy(out, packet.data.data(), size);
      *got = size;
      if (from != nullptr) {
        *from = packet.from;
      }
      ++endpoint_->received;
      return Status::Ok;
    }
    // 没有包：把时间推到位（真实实现里这就是"等到了超时"）。
    // 非阻塞轮询（timeout 0）不推进时间：那是"看一眼就有/没有"，等 0 毫秒。
    // 以前这里无条件推 1ms，于是"每拍多花 1ms"会被算进被测的往返里 —— 量延迟的用例
    // 会量到轮的次数乘 1ms，而不是链路成本（NYCD-158 撞到过一次）。
    net_->clock().AdvanceMs(timeout_ms);
    net_->Pump();
    return Status::Timeout;
  }

  std::uint16_t bound_port() const override { return endpoint_->internal.port; }

  void Close() override { closed_ = true; }

  std::uint64_t sent() const { return sent_; }
  const UdpAddress& local() const { return endpoint_->internal; }

 private:
  VirtualNet* net_;
  SimEndpoint* endpoint_;
  bool closed_{false};
  std::uint64_t sent_{0};
};

}  // namespace detail

inline SimNat::SimNat(VirtualNet* net, NatKind kind, std::uint32_t index)
    : net_(net), kind_(kind), index_(index) {}

inline UdpAddress SimNat::external(std::uint16_t mapped_port) const {
  char host[64];
  std::snprintf(host, sizeof(host), "192.0.2.%u", index_);
  return detail::MakeAddress(host, mapped_port);
}

inline UdpAddress SimNat::TranslateOutbound(const UdpAddress& inner, const UdpAddress& destination) {
  for (auto& entry : mappings_) {
    const bool same_inner = entry.second.inner_port == inner.port;
    const bool same_destination =
        entry.second.destination == destination ||
        (entry.second.destination.port == destination.port &&
         std::strcmp(entry.second.destination.host, destination.host) == 0);
    if (same_inner && (kind_ != NatKind::kSymmetric || same_destination)) {
      return external(entry.first);
    }
  }
  const std::uint16_t allocated = next_port_++;
  mappings_[allocated] = Mapping{inner.port, destination};
  return external(allocated);
}

inline bool SimNat::AllowInbound(std::uint16_t mapped_port, const UdpAddress& source,
                                 std::uint16_t* inner_port) const {
  if (kind_ == NatKind::kBlocked) {
    return false;
  }
  const auto found = mappings_.find(mapped_port);
  if (found == mappings_.end()) {
    return false;  // 没有映射 = 没人往外发过 = 一律丢（这就是 NAPT 的过滤行为）
  }
  if (kind_ == NatKind::kSymmetric && !(found->second.destination == source)) {
    // 对称型：只接"这个映射存在的那个目标"的回包。
    return false;
  }
  *inner_port = found->second.inner_port;
  return true;
}

inline UdpAddress VirtualNet::AddPublicEndpoint(const char* host, std::uint16_t port) {
  auto endpoint = std::make_unique<SimEndpoint>();
  endpoint->internal = detail::MakeAddress(host, port);
  const UdpAddress address = endpoint->internal;
  endpoints_.push_back(std::move(endpoint));
  return address;
}

inline SimNat* VirtualNet::AddNat(NatKind kind) {
  const std::uint32_t index = static_cast<std::uint32_t>(nats_.size()) + 1;
  nats_.push_back(std::make_unique<SimNat>(this, kind, index));
  return nats_.back().get();
}

inline std::unique_ptr<UdpSocket> VirtualNet::AddHostSocket(SimNat* nat, const char* label) {
  auto endpoint = std::make_unique<SimEndpoint>();
  char host[64];
  // 内网地址按"属于哪台 NAT"编址：10.0.<nat 序号>.2。公网主机用 10.0.99.2（没有 NAT）。
  // 这一位决定了 Deliver 里"跨 NAT 不可达"的判定，写错会让两台机器在测试里直接互通。
  const unsigned nat_index = nat == nullptr ? 99u : static_cast<unsigned>(nat->index());
  std::snprintf(host, sizeof(host), "10.0.%u.2", nat_index);
  // 内网端口按标签散列：同一测试里的两台机器必须落在不同端口上，否则"自己的包发给自己"。
  std::uint32_t hash = 0;
  for (const char* cursor = label; *cursor != '\0'; ++cursor) {
    hash = hash * 31u + static_cast<std::uint8_t>(*cursor);
  }
  endpoint->internal = detail::MakeAddress(host, static_cast<std::uint16_t>(30000 + hash % 20000));
  SimEndpoint* raw = endpoint.get();
  endpoints_.push_back(std::move(endpoint));
  return std::make_unique<detail::SimSocket>(this, raw);
}

inline void VirtualNet::SetLoss(double ratio, std::uint64_t seed) {
  loss_ = ratio;
  loss_enabled_ = ratio > 0.0;
  rng_.seed(seed);
}

inline void VirtualNet::SetReorderMs(std::uint32_t max_delay_ms) { reorder_ms_ = max_delay_ms; }

inline void VirtualNet::SetBaseDelayMs(std::uint32_t base_ms) { base_delay_ms_ = base_ms; }

inline void VirtualNet::EnableStunResponder(bool enabled) { stun_responder_ = enabled; }

inline void VirtualNet::SetStunReplyDelay(bool delayed) { stun_reply_delay_ = delayed; }

inline bool VirtualNet::RollDrop() {
  if (!loss_enabled_) {
    return false;
  }
  std::uniform_real_distribution<double> dist(0.0, 1.0);
  return dist(rng_) < loss_;
}

inline std::uint32_t VirtualNet::RollDelayMs() {
  if (reorder_ms_ == 0) {
    return 0;
  }
  std::uniform_int_distribution<std::uint32_t> dist(0, reorder_ms_);
  return dist(rng_);
}

inline SimNat* VirtualNet::NatOfHost(const UdpAddress& internal) {
  std::uint32_t index = 0;
  if (std::sscanf(internal.host, "10.0.%u.2", &index) != 1 || index < 1 ||
      index > nats_.size()) {
    return nullptr;  // 公网主机（10.0.99.2）与陌生地址都落在这一支
  }
  return nats_[index - 1].get();
}

inline SimEndpoint* VirtualNet::FindEndpoint(const UdpAddress& address) {
  for (auto& endpoint : endpoints_) {
    if (endpoint->internal == address) {
      return endpoint.get();
    }
  }
  return nullptr;
}

inline void VirtualNet::Deliver(const UdpAddress& from, const UdpAddress& to, const std::uint8_t* data,
                                std::size_t size) {
  SimEndpoint* sender = FindEndpoint(from);
  if (sender == nullptr) {
    ++dropped_;  // 不存在的来源：丢
    return;
  }

  SimNat* sender_nat = NatOfHost(sender->internal);

  // 目的地址是不是某台 NAT 的外网地址？
  SimNat* destination_nat = nullptr;
  for (auto& nat : nats_) {
    if (nat->external(to.port) == to) {
      destination_nat = nat.get();
      break;
    }
  }

  // 内网地址**跨 NAT 不可达**：一台机器往 10.0.<别的 NAT>.2 发包必须被丢掉。
  // 这一条是"两台机器各自在自己家 NAT 后面"的核心事实 —— 少了它，测试里的两台机器会
  // 直接用私有地址互通，打洞永远"成功"，而那正是真实网络里最不会发生的事。
  // 判定必须在**翻译之前**做：翻译之后的目的地已经是内网地址，那时再比就已经晚了。
  if (destination_nat == nullptr) {
    SimEndpoint* raw_receiver = FindEndpoint(to);
    // "跨 NAT 不可达"只对**两台各自在自己 NAT 后面**的机器成立。公网目的地（NatOfHost
    // 返回空：STUN 服务端、中继）从任何地方都可达 —— 这正是打洞与中继存在的理由；
    // 把公网目的地也判成不可达，会让夹具里的 STUN 探测与中继转发永远没有回包。
    SimNat* receiver_nat = raw_receiver == nullptr ? nullptr : NatOfHost(raw_receiver->internal);
    if (raw_receiver != nullptr && receiver_nat != nullptr && receiver_nat != sender_nat) {
      ++dropped_;
      return;
    }
  }

  // 出站：发送方在内网且目的不在同一台 NAT 后时，来源翻译成 NAT 外网地址。
  UdpAddress source = from;
  if (sender_nat != nullptr && sender_nat != destination_nat) {
    source = sender_nat->TranslateOutbound(sender->internal, to);
  }

  // STUN 应答平替（见 EnableStunResponder）。判定放在翻译之后：XOR-MAPPED-ADDRESS 要的
  // 正是 source（服务端"看到"的那个地址），先算好再回答才不会把内网地址答回去。
  if (stun_responder_ && destination_nat == nullptr && size >= 20 && data[0] == 0x00 &&
      data[1] == 0x01) {
    std::uint8_t reply[40];
    std::size_t wrote = 0;
    if (detail::BuildStunBindingSuccess(to, data, size, source, reply, sizeof(reply), &wrote)) {
      Packet packet;
      packet.from = to;
      packet.to = from;  // 回给发送方的**内网**地址：入站过滤已经在上面的逻辑里体现过
      packet.data.assign(reply, reply + wrote);
      packet.order = ++order_;
      packet.deliver_at_ms = now_ms() + (stun_reply_delay_ ? base_delay_ms_ : 0u);
      inflight_.push_back(std::move(packet));
    }
    ++dropped_;  // 请求本身不投递给"服务端"（它没有 socket）
    return;
  }

  UdpAddress destination = to;
  if (destination_nat != nullptr) {
    std::uint16_t inner_port = 0;
    if (!destination_nat->AllowInbound(to.port, source, &inner_port)) {
      ++dropped_;  // 没有映射 / 被过滤：这就是"打不进去"的那一跳
      return;
    }
    char inner_host[64];
    std::snprintf(inner_host, sizeof(inner_host), "10.0.%u.2", destination_nat->index());
    destination = detail::MakeAddress(inner_host, inner_port);
  }

  SimEndpoint* receiver = FindEndpoint(destination);
  if (receiver == nullptr) {
    ++dropped_;  // 没有路由
    return;
  }
  if (RollDrop()) {
    ++dropped_;
    return;
  }
  Packet packet;
  packet.from = source;
  packet.to = destination;
  packet.data.assign(data, data + size);
  packet.order = ++order_;
  const std::uint32_t delay = RollDelayMs();
  if (delay > 0) {
    ++reordered_;
  }
  packet.deliver_at_ms = now_ms() + base_delay_ms_ + delay;
  inflight_.push_back(std::move(packet));
}

inline UdpAddress VirtualNet::AddressOf(const UdpSocket* socket) const {
  const auto* sim = dynamic_cast<const detail::SimSocket*>(socket);
  return sim == nullptr ? UdpAddress{} : sim->local();
}

inline void VirtualNet::Pump() {
  const std::uint64_t now = now_ms();
  // 反复扫描到稳定：一条包投递后可能触发新的投递（本文档里不会，但保持语义清楚）。
  bool moved = true;
  while (moved) {
    moved = false;
    for (auto it = inflight_.begin(); it != inflight_.end();) {
      if (it->deliver_at_ms <= now) {
        SimEndpoint* receiver = FindEndpoint(it->to);
        if (receiver != nullptr) {
          receiver->inbox.push_back(std::move(*it));
          ++delivered_;
        }
        it = inflight_.erase(it);
        moved = true;
        continue;
      }
      ++it;
    }
  }
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_UDP_NAT_SIM_HPP_
