// UDP 打洞（udp_punch.hpp）与 STUN 客户端编解码的证据，全部跑在用户态 NAT 替身上。
//
// 三条结论各对应任务书里的一条验收：
//   1. 锥型 ↔ 锥型：两端隔着 NAT 同时开洞，成功，并且**同一条可靠流**能承载字节（绿）；
//   2. 对称型 ↔ 对称型：判死并给出可读原因，不白打 3 秒（红，附原因原文）；
//   3. 入站被完全过滤：3 秒预算用尽、原因里带上"几轮、收到几个包"（红 → 回退的依据）。
//
// 另外还钉住一条真实网络里的好消息：**一端对称、一端锥型仍可打通**（锥型那端收到
// peer-reflexive 探测后回 ack），这条如果退化成"看到对称型就放弃"，会白丢一大类连通性。

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/transport/stun.hpp"
#include "nycdesk/transport/udp_punch.hpp"
#include "nycdesk/transport/udp_stream.hpp"
#include "udp_nat_sim.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::FakeClock;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::protocol::NatMapping;
using nycdesk::test::NatKind;
using nycdesk::test::SimNat;
using nycdesk::test::VirtualNet;
using nycdesk::transport::MakeUdpPuncher;
using nycdesk::transport::MakeUdpStreamSocket;
using nycdesk::transport::PunchConfig;
using nycdesk::transport::PunchFailure;
using nycdesk::transport::PunchPeer;
using nycdesk::transport::PunchState;
using nycdesk::transport::UdpAddress;
using nycdesk::transport::UdpPuncher;
using nycdesk::transport::UdpStreamConfig;
using nycdesk::transport::UdpStreamSocket;

constexpr std::uint64_t kTicket = 0x0BADC0DE11223344ULL;

UdpAddress StunServer() {
  UdpAddress address;
  std::snprintf(address.host, sizeof(address.host), "198.51.100.1");
  address.port = 3478;
  return address;
}

struct Host {
  std::unique_ptr<nycdesk::transport::UdpSocket> socket;
  UdpAddress inner;
  UdpAddress observed;  // STUN 探测之后 NAT 给这个 socket 分配的映射
};

// 建一台"机器"并模拟它先向 STUN 发过包（TranslateOutbound 的副作用就是建映射，
// 与真实 STUN 请求建立映射是同一件事）。
Host MakeHost(VirtualNet& net, SimNat* nat, const char* label) {
  Host host;
  host.socket = net.AddHostSocket(nat, label);
  host.inner = net.AddressOf(host.socket.get());
  host.observed = nat->TranslateOutbound(host.inner, StunServer());
  return host;
}

PunchPeer PeerOf(const Host& other, NatMapping mapping) {
  PunchPeer peer;
  peer.observed = other.observed;
  peer.local = other.inner;
  peer.supports = true;
  peer.mapping = mapping;
  return peer;
}

// 交替推进两端，直到任一端脱离 kProbing。Step(5) 在空轮询时把 FakeClock 推进 5ms，
// 所以"真实等待"被建模成确定性的毫秒推进。
PunchState DriveUntilDone(UdpPuncher* a, UdpPuncher* b, VirtualNet& net, std::uint32_t budget_ms) {
  // 必须**两端都**打完才算成功：只有一端 Punched 时另一端的通道还没建起来，
  // 那种情况下 TakeStream 返回 nullptr，而"拿半个打洞去传数据"是本测试要防的假绿。
  const std::uint64_t deadline = net.now_ms() + budget_ms;
  for (int guard = 0; guard < 400000; ++guard) {
    const PunchState state_a = a->Step(5);
    if (state_a == PunchState::kFailed) {
      return PunchState::kFailed;
    }
    PunchState state_b = PunchState::kPunched;
    if (b != nullptr) {
      state_b = b->Step(5);
      if (state_b == PunchState::kFailed) {
        return PunchState::kFailed;
      }
    }
    if (state_a == PunchState::kPunched && state_b == PunchState::kPunched) {
      return PunchState::kPunched;
    }
    if (net.now_ms() >= deadline) {
      return PunchState::kProbing;
    }
  }
  return PunchState::kProbing;
}

// 在打洞成功的那对通道上传一段字节，验证"可靠流真的跑起来了"。
std::size_t TransferThrough(std::unique_ptr<UdpStreamSocket> a, std::unique_ptr<UdpStreamSocket> b,
                            std::size_t total) {
  a->SetTimeout(50, 50);
  b->SetTimeout(50, 50);
  std::vector<std::uint8_t> payload(total);
  for (std::size_t index = 0; index < total; ++index) {
    payload[index] = static_cast<std::uint8_t>((index * 13u + 7u) & 0xFF);
  }
  std::vector<std::uint8_t> buffer(2048);
  std::size_t sent = 0;
  std::size_t received = 0;
  bool content_ok = true;
  for (int guard = 0; guard < 100000 && received < total; ++guard) {
    if (sent < total) {
      std::size_t accepted = 0;
      a->SendSome(MakeSpan(payload.data() + sent, std::min(buffer.size(), total - sent)), &accepted);
      sent += accepted;
    }
    std::size_t tick = 0;
    a->SendSome(MakeSpan(nullptr, 0), &tick);  // 驱动发送侧的重传（单线程测试的必要动作）
    std::size_t got = 0;
    if (b->Recv(buffer.data(), buffer.size(), &got) == Status::Ok && got > 0) {
      for (std::size_t index = 0; index < got; ++index) {
        if (received + index < total && buffer[index] != payload[received + index]) {
          content_ok = false;
        }
      }
      received += got;
    }
  }
  return content_ok ? received : 0;
}

}  // namespace

// ---- STUN 编解码（独立向量，不用自己编自己解） ----

TEST(udp_stun_builds_binding_request_matching_rfc5769) {
  // RFC 5769 §2.1 的样例请求前 20 字节（事务 ID b7e7a701bc34d686fa87dfae）。
  const std::uint8_t transaction[12] = {0xB7, 0xE7, 0xA7, 0x01, 0xBC, 0x34,
                                        0xD6, 0x86, 0xFA, 0x87, 0xDF, 0xAE};
  std::vector<std::uint8_t> request;
  nycdesk::transport::BuildBindingRequest(transaction, &request);
  CHECK_EQ(request.size(), 20u);
  const std::uint8_t expected_prefix[8] = {0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};
  CHECK(std::memcmp(request.data(), expected_prefix, sizeof(expected_prefix)) == 0);
  CHECK(std::memcmp(request.data() + 8, transaction, sizeof(transaction)) == 0);
}

TEST(udp_stun_parses_xor_mapped_address) {
  // 手写一条 Binding Success（RFC 5389 §15.2 的布局），不经过任何本仓库的编码函数：
  //   type=0x0101 length=12 cookie=0x2112A442 txid(12) | 0x0020 len=8 0 family=1 port xip
  std::uint8_t response[32] = {0x01, 0x01, 0x00, 0x0C, 0x21, 0x12, 0xA4, 0x42,
                               0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                               0x99, 0xAA, 0xBB, 0xCC,
                               0x00, 0x20, 0x00, 0x08, 0x00, 0x01, 0xA1, 0x47,
                               0xE1, 0x12, 0xA6, 0x43};
  nycdesk::transport::StunBindingResult result;
  CHECK(nycdesk::transport::ParseBindingResponse(MakeSpan(response, sizeof(response)), &result));
  CHECK_EQ(result.mapped_port, static_cast<std::uint16_t>(32853));
  CHECK(std::strcmp(result.mapped_host, "192.0.2.1") == 0);
}

TEST(udp_stun_rejects_malformed_responses) {
  std::uint8_t response[32] = {0x01, 0x01, 0x00, 0x0C, 0x21, 0x12, 0xA4, 0x42,
                               0,    0,    0,    0,    0,    0,    0,    0,
                               0,    0,    0,    0,
                               0x00, 0x20, 0x00, 0x08, 0x00, 0x01, 0xA1, 0x47,
                               0xE1, 0x12, 0xA6, 0x43};
  nycdesk::transport::StunBindingResult result;
  // 坏 magic cookie
  std::uint8_t bad_cookie[32];
  std::memcpy(bad_cookie, response, sizeof(response));
  bad_cookie[4] = 0xDE;
  CHECK(!nycdesk::transport::ParseBindingResponse(MakeSpan(bad_cookie, sizeof(bad_cookie)), &result));
  // 类型不对（Binding Request 不是回包）
  std::uint8_t bad_type[32];
  std::memcpy(bad_type, response, sizeof(response));
  bad_type[1] = 0x03;  // 0x0003 = Allocate Request（不是回包）
  CHECK(!nycdesk::transport::ParseBindingResponse(MakeSpan(bad_type, sizeof(bad_type)), &result));
  // 属性长度越界
  std::uint8_t bad_length[32];
  std::memcpy(bad_length, response, sizeof(response));
  bad_length[23] = 0x40;
  CHECK(!nycdesk::transport::ParseBindingResponse(MakeSpan(bad_length, sizeof(bad_length)), &result));
  // 没有 XOR-MAPPED-ADDRESS（body 空）
  std::uint8_t empty_body[20] = {0x01, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};
  CHECK(!nycdesk::transport::ParseBindingResponse(MakeSpan(empty_body, sizeof(empty_body)), &result));
}

// ---- 打洞：锥型 ↔ 锥型（绿） ----

TEST(udp_punch_cone_to_cone_establishes_stream) {
  FakeClock clock;
  VirtualNet net(clock);
  SimNat* nat_a = net.AddNat(NatKind::kCone);
  SimNat* nat_b = net.AddNat(NatKind::kCone);
  Host host_a = MakeHost(net, nat_a, "punch-a");
  Host host_b = MakeHost(net, nat_b, "punch-b");

  PunchConfig config;
  auto puncher_a = MakeUdpPuncher(std::move(host_a.socket),
                                  PeerOf(host_b, NatMapping::EndpointIndependent), kTicket, config,
                                  clock);
  auto puncher_b = MakeUdpPuncher(std::move(host_b.socket),
                                  PeerOf(host_a, NatMapping::EndpointIndependent), kTicket, config,
                                  clock);
  CHECK(puncher_a != nullptr && puncher_b != nullptr);

  const PunchState state = DriveUntilDone(puncher_a.get(), puncher_b.get(), net, 3000);
  std::printf("    [punch cone->cone] state_a=%d state_b=%d\n    reason_a: %s\n    reason_b: %s\n",
              static_cast<int>(puncher_a->Step(0)), static_cast<int>(puncher_b->Step(0)),
              puncher_a->reason().c_str(), puncher_b->reason().c_str());
  CHECK(state == PunchState::kPunched);
  CHECK(puncher_a->stats().probes_received > 0);
  CHECK(puncher_b->stats().probes_received > 0);

  // 打洞 **之后** 再开丢包：证明交出去的是同一条（能扛丢包的）通道，而不是"能打洞但传不动"。
  net.SetLoss(0.05, 424242);
  UdpStreamConfig stream_config;
  auto stream_a = puncher_a->TakeStream(stream_config);
  auto stream_b = puncher_b->TakeStream(stream_config);
  CHECK(stream_a != nullptr);
  CHECK(stream_b != nullptr);
  const std::size_t moved = TransferThrough(std::move(stream_a), std::move(stream_b), 64 * 1024);
  std::printf("    [punch cone->cone] stream moved=%zu bytes\n", moved);
  CHECK_EQ(moved, 64u * 1024u);
}

// ---- 打洞：对称型 ↔ 锥型（仍可打通，靠 peer-reflexive 学习） ----

TEST(udp_punch_symmetric_to_cone_still_works) {
  FakeClock clock;
  VirtualNet net(clock);
  SimNat* nat_sym = net.AddNat(NatKind::kSymmetric);
  SimNat* nat_cone = net.AddNat(NatKind::kCone);
  Host host_sym = MakeHost(net, nat_sym, "punch-sym");
  Host host_cone = MakeHost(net, nat_cone, "punch-cone");

  // 对称那一侧测出来的是 AddressPortDependent，锥型那一侧是 EndpointIndependent ——
  // 两侧的 local_mapping 必须各按各的填，否则判死逻辑会误伤（这正是本测试要钉住的）。
  PunchConfig config_sym;
  config_sym.local_mapping = NatMapping::AddressPortDependent;
  PunchConfig config_cone;
  config_cone.local_mapping = NatMapping::EndpointIndependent;
  auto puncher_sym = MakeUdpPuncher(std::move(host_sym.socket),
                                    PeerOf(host_cone, NatMapping::EndpointIndependent), kTicket,
                                    config_sym, clock);
  auto puncher_cone = MakeUdpPuncher(std::move(host_cone.socket),
                                     PeerOf(host_sym, NatMapping::AddressPortDependent), kTicket,
                                     config_cone, clock);
  const PunchState state = DriveUntilDone(puncher_sym.get(), puncher_cone.get(), net, 3000);
  const auto sym_stats = puncher_sym->stats();
  const auto cone_stats = puncher_cone->stats();
  std::printf("    [punch sym->cone] state=%d elapsed=%llums\n      sym: %s\n      cone: %s\n",
              static_cast<int>(state), static_cast<unsigned long long>(net.now_ms()),
              puncher_sym->reason().c_str(), puncher_cone->reason().c_str());
  std::printf("      sym probe_tx=%u probe_rx=%u ack_tx=%u ack_rx=%u drop=%u targets=%zu\n"
              "      cone probe_tx=%u probe_rx=%u ack_tx=%u ack_rx=%u drop=%u targets=%zu\n",
              sym_stats.probes_sent, sym_stats.probes_received, sym_stats.acks_sent,
              sym_stats.acks_received, sym_stats.datagrams_dropped, puncher_sym->targets().size(),
              cone_stats.probes_sent, cone_stats.probes_received, cone_stats.acks_sent,
              cone_stats.acks_received, cone_stats.datagrams_dropped, puncher_cone->targets().size());
  std::printf("      net delivered=%llu dropped=%llu\n",
              static_cast<unsigned long long>(net.delivered()),
              static_cast<unsigned long long>(net.dropped()));
  CHECK(state == PunchState::kPunched);
}

// ---- 打洞：对称型 ↔ 对称型（判死，红） ----

TEST(udp_punch_symmetric_to_symmetric_is_refused) {
  FakeClock clock;
  VirtualNet net(clock);
  SimNat* nat_a = net.AddNat(NatKind::kSymmetric);
  SimNat* nat_b = net.AddNat(NatKind::kSymmetric);
  Host host_a = MakeHost(net, nat_a, "punch-ss-a");
  Host host_b = MakeHost(net, nat_b, "punch-ss-b");

  PunchConfig config;
  config.local_mapping = NatMapping::AddressPortDependent;
  auto puncher_a = MakeUdpPuncher(std::move(host_a.socket),
                                   PeerOf(host_b, NatMapping::AddressPortDependent), kTicket, config,
                                   clock);
  const PunchState state = puncher_a->Step(0);
  std::printf("    [punch sym->sym] state=%d reason=%s\n", static_cast<int>(state),
              puncher_a->reason().c_str());
  CHECK(state == PunchState::kFailed);
  CHECK(puncher_a->failure() == PunchFailure::kSymmetricToSymmetric);
  CHECK(puncher_a->reason().find("对称") != std::string::npos);
  // 判死必须在**第一步**就发生：白打 3 秒是这一条要消灭的行为。
  CHECK_EQ(net.now_ms(), 0u);
}

// ---- 打洞：入站被完全过滤 → 3 秒超时（红 → 回退） ----

TEST(udp_punch_blocked_nat_times_out_at_budget) {
  FakeClock clock;
  VirtualNet net(clock);
  SimNat* nat_a = net.AddNat(NatKind::kCone);
  SimNat* nat_b = net.AddNat(NatKind::kBlocked);
  Host host_a = MakeHost(net, nat_a, "punch-blocked-a");
  Host host_b = MakeHost(net, nat_b, "punch-blocked-b");

  PunchConfig config;
  auto puncher_a = MakeUdpPuncher(std::move(host_a.socket),
                                   PeerOf(host_b, NatMapping::Unknown), kTicket, config, clock);
  const PunchState state = DriveUntilDone(puncher_a.get(), nullptr, net, 5000);
  std::printf("    [punch blocked] state=%d elapsed=%llums reason=%s\n", static_cast<int>(state),
              static_cast<unsigned long long>(net.now_ms()), puncher_a->reason().c_str());
  CHECK(state == PunchState::kFailed);
  CHECK(puncher_a->failure() == PunchFailure::kTimeout);
  // 预算必须真的用满 3 秒（少了 = 提前放弃，多了 = 让用户多等）。
  CHECK(net.now_ms() >= 3000);
  CHECK(net.now_ms() < 3300);
  // 原因里必须带可复现的数字，不许只是"超时"两个字。
  CHECK(puncher_a->reason().find("3000ms") != std::string::npos);
  CHECK(puncher_a->stats().probes_sent >= 18);  // 3000/150 = 20 轮，允许一拍误差
}

// ---- 对端不支持时立刻给出原因，不要打满 3 秒 ----

TEST(udp_punch_unsupported_peer_fails_fast) {
  FakeClock clock;
  VirtualNet net(clock);
  SimNat* nat = net.AddNat(NatKind::kCone);
  Host host = MakeHost(net, nat, "punch-unsupported");

  PunchConfig config;
  PunchPeer peer;
  peer.supports = false;
  auto puncher = MakeUdpPuncher(std::move(host.socket), peer, kTicket, config, clock);
  CHECK(puncher->Step(0) == PunchState::kFailed);
  CHECK(puncher->failure() == PunchFailure::kPeerUnsupported);
  CHECK(puncher->reason().find("不支持") != std::string::npos);
}
