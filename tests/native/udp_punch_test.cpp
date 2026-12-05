// UDP 打洞（udp_punch.hpp）与 STUN 客户端编解码的证据，全部跑在用户态 NAT 替身上。
//
// 三条结论各对应任务书里的一条验收：
//   1. 锥型 ↔ 锥型：两端隔着 NAT 同时开洞，成功，并且**同一条可靠流**能承载字节（绿）；
//   2. 对称型 ↔ 对称型：判死并给出可读原因，不白打 3 秒（红，附原因原文）；
//   3. 入站被完全过滤：3 秒预算用尽、原因里带上"几轮、收到几个包"（红 → 回退的依据）。
//
// 另外还钉住一条真实网络里的好消息：**一端对称、一端锥型仍可打通**（锥型那端收到
// peer-reflexive 探测后回 ack），这条如果退化成"看到对称型就放弃"，会白丢一大类连通性。
//
// 夹具（建 NAT / 建机器 / 双端驱动 / 字节搬运）在 udp_test_support.hpp，本文件只写"差别"。

#include <cstdio>
#include <cstring>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/transport/stun.hpp"
#include "nycdesk/transport/udp_punch.hpp"
#include "nycdesk/transport/udp_stream.hpp"
#include "udp_test_support.hpp"

namespace {

using nycdesk::FakeClock;
using nycdesk::MakeSpan;
using nycdesk::protocol::NatMapping;
using nycdesk::transport::MakeUdpPuncher;
using nycdesk::transport::PunchConfig;
using nycdesk::transport::PunchFailure;
using nycdesk::transport::PunchPeer;
using nycdesk::transport::PunchState;
using nycdesk::transport::UdpStreamConfig;
using nycdesk::test::DrivePunch;
using nycdesk::test::MakeUdpHost;
using nycdesk::test::NatKind;
using nycdesk::test::SimNat;
using nycdesk::test::TransferBytes;
using nycdesk::test::UdpHost;
using nycdesk::test::VirtualNet;

constexpr std::uint64_t kTicket = 0x0BADC0DE11223344ULL;

PunchPeer PeerOf(const UdpHost& other, NatMapping mapping) {
  PunchPeer peer;
  peer.observed = other.observed;
  peer.local = other.inner;
  peer.supports = true;
  peer.mapping = mapping;
  return peer;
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
  //   type=0x0101 length=12 cookie=0x2112A442 txid(12) | 0x0020 len=8 reserved family port xip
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
  std::uint8_t mutated[32];
  auto rejects = [&result](const std::uint8_t* bytes, std::size_t size) {
    return !nycdesk::transport::ParseBindingResponse(MakeSpan(bytes, size), &result);
  };
  // 坏 magic cookie
  std::memcpy(mutated, response, sizeof(response));
  mutated[4] = 0xDE;
  CHECK(rejects(mutated, sizeof(mutated)));
  // 类型不对（Allocate Request 不是回包）
  std::memcpy(mutated, response, sizeof(response));
  mutated[1] = 0x03;
  CHECK(rejects(mutated, sizeof(mutated)));
  // 属性长度越界
  std::memcpy(mutated, response, sizeof(response));
  mutated[23] = 0x40;
  CHECK(rejects(mutated, sizeof(mutated)));
  // 没有 XOR-MAPPED-ADDRESS（body 空）
  std::uint8_t empty_body[20] = {0x01, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};
  CHECK(rejects(empty_body, sizeof(empty_body)));
}

// ---- 打洞：锥型 ↔ 锥型（绿） ----

TEST(udp_punch_cone_to_cone_establishes_stream) {
  FakeClock clock;
  VirtualNet net(clock);
  SimNat* nat_a = net.AddNat(NatKind::kCone);
  SimNat* nat_b = net.AddNat(NatKind::kCone);
  UdpHost host_a = MakeUdpHost(net, nat_a, "punch-a");
  UdpHost host_b = MakeUdpHost(net, nat_b, "punch-b");

  PunchConfig config;
  auto puncher_a = MakeUdpPuncher(std::move(host_a.socket),
                                  PeerOf(host_b, NatMapping::EndpointIndependent), kTicket, config,
                                  clock);
  auto puncher_b = MakeUdpPuncher(std::move(host_b.socket),
                                  PeerOf(host_a, NatMapping::EndpointIndependent), kTicket, config,
                                  clock);
  CHECK(puncher_a != nullptr && puncher_b != nullptr);

  const PunchState state = DrivePunch(puncher_a.get(), puncher_b.get(), net, 3000);
  std::printf("    [punch cone->cone] state=%d\n      a: %s\n      b: %s\n",
              static_cast<int>(state), puncher_a->reason().c_str(), puncher_b->reason().c_str());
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
  const std::size_t moved = TransferBytes(stream_a.get(), stream_b.get(), 64 * 1024, 2048).received;
  std::printf("    [punch cone->cone] stream moved=%zu bytes\n", moved);
  CHECK_EQ(moved, 64u * 1024u);
}

// ---- 打洞阶段量到的 RTT 必须跟着注入的延迟走（NYCD-158 裁决 1）----
//
// 为什么这一条单独存在：可靠流的初始 RTO 从 `stats().rtt_ms` 推，而 RTO 只比 RTT 小一点
// 就会"每一片都被当成丢包"。所以量到的 RTT 必须是真的往返，不是某一轮的间隔。
//
// 红过的方式：把 ack 里回带的 token 改成固定 0（即回到 reserved 语义）→ 一对 (probe, ack)
// 对不上，`rtt_samples` 恒 0、`rtt_ms` 恒 0，本用例第一条断言红。
TEST(udp_punch_rtt_sample_tracks_injected_delay) {
  struct Case {
    std::uint32_t one_way_ms;
    const char* label;
  };
  for (const Case& item : {Case{150, "150ms"}, Case{300, "300ms"}, Case{600, "600ms"}}) {
    FakeClock clock;
    VirtualNet net(clock);
    net.SetBaseDelayMs(item.one_way_ms);
    SimNat* nat_a = net.AddNat(NatKind::kCone);
    SimNat* nat_b = net.AddNat(NatKind::kCone);
    UdpHost host_a = MakeUdpHost(net, nat_a, "rtt-a");
    UdpHost host_b = MakeUdpHost(net, nat_b, "rtt-b");

    PunchConfig config;
    config.timeout_ms = 8000;  // 600ms 单向时第一轮样本要 1.2s 才回来，3000ms 预算勉强够，留余量
    auto puncher_a = MakeUdpPuncher(std::move(host_a.socket),
                                    PeerOf(host_b, NatMapping::EndpointIndependent), kTicket, config,
                                    clock);
    auto puncher_b = MakeUdpPuncher(std::move(host_b.socket),
                                    PeerOf(host_a, NatMapping::EndpointIndependent), kTicket, config,
                                    clock);
    const PunchState state = DrivePunch(puncher_a.get(), puncher_b.get(), net, config.timeout_ms);
    const nycdesk::transport::PunchStats stats = puncher_a->stats();
    std::printf("    [rtt sample %s] state=%d rtt_ms=%u samples=%u derived_rto=%u%c", item.label,
                static_cast<int>(state), stats.rtt_ms, stats.rtt_samples,
                nycdesk::transport::DeriveInitialRtoMs(stats.rtt_ms), static_cast<char>(10));
    CHECK(state == PunchState::kPunched);
    CHECK(stats.rtt_samples > 0);
    // 往返 ≈ 2×单向。下界是硬的（样本不可能小于 2×单向），上界给 1.5 倍余量（EWMA + 轮次粒度）。
    CHECK(stats.rtt_ms >= 2 * item.one_way_ms);
    CHECK(stats.rtt_ms <= (2 * item.one_way_ms) * 3 / 2);
  }
}

// ---- 打洞：对称型 ↔ 锥型（仍可打通，靠 peer-reflexive 学习） ----

TEST(udp_punch_symmetric_to_cone_still_works) {
  FakeClock clock;
  VirtualNet net(clock);
  SimNat* nat_sym = net.AddNat(NatKind::kSymmetric);
  SimNat* nat_cone = net.AddNat(NatKind::kCone);
  UdpHost host_sym = MakeUdpHost(net, nat_sym, "punch-sym");
  UdpHost host_cone = MakeUdpHost(net, nat_cone, "punch-cone");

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
  const PunchState state = DrivePunch(puncher_sym.get(), puncher_cone.get(), net, 3000);
  const auto sym_stats = puncher_sym->stats();
  const auto cone_stats = puncher_cone->stats();
  std::printf("    [punch sym->cone] state=%d elapsed=%llums\n      sym: %s\n      cone: %s\n",
              static_cast<int>(state), static_cast<unsigned long long>(net.now_ms()),
              puncher_sym->reason().c_str(), puncher_cone->reason().c_str());
  // 锥型那端必须多出一个 target（peer-reflexive），这是"仍然打得通"的机制证据。
  std::printf("      targets sym=%zu cone=%zu probe_rx sym=%u cone=%u\n",
              puncher_sym->targets().size(), puncher_cone->targets().size(),
              sym_stats.probes_received, cone_stats.probes_received);
  CHECK(state == PunchState::kPunched);
  CHECK(puncher_cone->targets().size() >= 3);
}

// ---- 打洞：对称型 ↔ 对称型（判死，红） ----

TEST(udp_punch_symmetric_to_symmetric_is_refused) {
  FakeClock clock;
  VirtualNet net(clock);
  SimNat* nat_a = net.AddNat(NatKind::kSymmetric);
  SimNat* nat_b = net.AddNat(NatKind::kSymmetric);
  UdpHost host_a = MakeUdpHost(net, nat_a, "punch-ss-a");
  UdpHost host_b = MakeUdpHost(net, nat_b, "punch-ss-b");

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
  UdpHost host_a = MakeUdpHost(net, nat_a, "punch-blocked-a");
  UdpHost host_b = MakeUdpHost(net, nat_b, "punch-blocked-b");

  PunchConfig config;
  auto puncher_a = MakeUdpPuncher(std::move(host_a.socket),
                                   PeerOf(host_b, NatMapping::Unknown), kTicket, config, clock);
  const PunchState state = DrivePunch(puncher_a.get(), nullptr, net, 5000);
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
  UdpHost host = MakeUdpHost(net, nat, "punch-unsupported");

  PunchConfig config;
  PunchPeer peer;
  peer.supports = false;
  auto puncher = MakeUdpPuncher(std::move(host.socket), peer, kTicket, config, clock);
  CHECK(puncher->Step(0) == PunchState::kFailed);
  CHECK(puncher->failure() == PunchFailure::kPeerUnsupported);
  CHECK(puncher->reason().find("不支持") != std::string::npos);
}
