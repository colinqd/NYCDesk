// 可靠有序 UDP 字节流（udp_stream.hpp）的证据：丢包 + 乱序下 1 MiB 一个字节不差。
//
// 为什么这条必须存在（它是本任务"绿"的核心）：会话 TLS 建立在这条流上，而 TLS 记录层
// 假设"读到的字节是按序、不丢、不重的"。UDP 上这三条一条都不成立。没有重传/SACK/退避的那
// 一版在 5% 丢包下**永远卡在第一片**（红实验原文见 reports/NYCD-147.md §红实验），
// 表现是握手 Recv 一直 Timeout，而不是任何可读的报错。

#include <cstdio>

#include "mini_test.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/transport/udp_stream.hpp"
#include "udp_test_support.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::FakeClock;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::transport::MakeUdpStreamSocket;
using nycdesk::transport::UdpAddress;
using nycdesk::transport::UdpStreamConfig;
using nycdesk::transport::UdpStreamSocket;
using nycdesk::test::MakeUdpHost;
using nycdesk::test::TransferBytes;
using nycdesk::test::UdpHost;
using nycdesk::test::VirtualNet;

struct StreamPair {
  std::unique_ptr<UdpStreamSocket> a;
  std::unique_ptr<UdpStreamSocket> b;
};

// 在虚拟网络上建一对可靠流（直连，没有 NAT：这一条验的是可靠层，不是打洞）。
StreamPair MakePair(VirtualNet& net, std::uint64_t ticket, const UdpStreamConfig& config) {
  UdpHost host_a = MakeUdpHost(net, nullptr, "stream-a");
  UdpHost host_b = MakeUdpHost(net, nullptr, "stream-b");
  StreamPair duo;
  duo.a = MakeUdpStreamSocket(std::move(host_a.socket), host_b.inner, ticket, config, net.clock());
  duo.b = MakeUdpStreamSocket(std::move(host_b.socket), host_a.inner, ticket, config, net.clock());
  duo.a->SetTimeout(50, 50);
  duo.b->SetTimeout(50, 50);
  return duo;
}

}  // namespace

// 绿：5% 丢包 + 0~20ms 乱序下，1 MiB 按序、逐字节正确送达。
// 初值 RTO 的推导规则（NYCD-158 裁决 1）：2×RTT，夹在 [150ms, 2s]；没样本 → 地板。
//
// 为什么单独立一条：它是"远程场景不能用定值 200ms"这一条裁决的唯一实现，
// 而上层（打洞 → TakeStream）只有在它正确时才可能正确。
// 红过的方式：把上限 2000 改成 5000 → 5000 那一档断言红；把θ地板 150 改 100 → 50 那一档红。
TEST(udp_stream_rto_derived_from_measured_rtt) {
  using nycdesk::transport::DeriveInitialRtoMs;
  CHECK_EQ(DeriveInitialRtoMs(0), 150u);    // 没量到 → 地板
  CHECK_EQ(DeriveInitialRtoMs(50), 150u);   // 2×50=100 < 地板
  CHECK_EQ(DeriveInitialRtoMs(75), 150u);   // 正好踩地板
  CHECK_EQ(DeriveInitialRtoMs(300), 600u);  // 跨城
  CHECK_EQ(DeriveInitialRtoMs(600), 1200u);  // 用户现场 300ms 单向
  CHECK_EQ(DeriveInitialRtoMs(1200), 2000u); // 2×1200=2400 → 封顶
  CHECK_EQ(DeriveInitialRtoMs(5000), 2000u);
}

// 零初始化的 UdpStreamConfig（mtu == 0）必须按缺省 MTU 分片，而不是 1 字节一片
// （NYCD-350 F-08）。判据用 segments_sent：1000 字节在 1200 MTU 下是 1 片，
// 旧实现 payload_per_segment_=1 时第一拍就会发满 cwnd=10 片。
TEST(udp_stream_zero_mtu_uses_default_segment_size) {
  FakeClock clock;
  VirtualNet net(clock);
  UdpStreamConfig config{};
  config.mtu = 0;
  StreamPair duo = MakePair(net, 0x350008ULL, config);
  duo.a->SetTimeout(0, 0);
  duo.b->SetTimeout(0, 0);
  std::vector<std::uint8_t> payload(1000, 0x5A);
  std::size_t accepted = 0;
  CHECK_EQ(duo.a->SendSome(MakeSpan(payload.data(), payload.size()), &accepted), Status::Ok);
  CHECK_EQ(accepted, static_cast<std::size_t>(1000));
  CHECK_EQ(duo.a->stats().segments_sent, static_cast<std::uint64_t>(1));
  CHECK_EQ(duo.a->stats().bytes_sent,
           static_cast<std::uint64_t>(nycdesk::transport::kUdpStreamHeaderBytes + 1000));
}

// SendSome 的契约（NYCD-331）：缓冲满时只收下能收的部分并返回 Ok，*sent 是已收下的字节数。
// 旧实现返回 Busy，调用方（Channel / TLS 记录层）把 Busy 当硬错误且不消费 *sent，
// 下一拍重发已经收下的半条 TLS 记录 → 对端记录 MAC 失败。
TEST(udp_stream_send_some_reports_partial_accept_as_ok) {
  FakeClock clock;
  VirtualNet net(clock);
  UdpStreamConfig config;
  config.tx_buffer_limit_bytes = 512;
  StreamPair duo = MakePair(net, 0x331331ULL, config);
  duo.a->SetTimeout(0, 0);
  duo.b->SetTimeout(0, 0);
  std::vector<std::uint8_t> payload(4096, 0x5A);
  std::size_t accepted = 0;
  const Status status = duo.a->SendSome(MakeSpan(payload.data(), payload.size()), &accepted);
  CHECK(status == Status::Ok);
  CHECK(accepted > 0);
  CHECK(accepted < payload.size());
  CHECK(accepted <= config.tx_buffer_limit_bytes);
}

// Send（全量发送）在缓冲满时必须等空间，而不是把 Busy 当结果立刻返回（NYCD-331）。
// 对端不 ack 时等到 send_timeout 返回 Timeout；旧实现第一拍就返回 Busy。
TEST(udp_stream_send_waits_for_space_instead_of_returning_busy) {
  FakeClock clock;
  VirtualNet net(clock);
  UdpStreamConfig config;
  config.tx_buffer_limit_bytes = 512;
  StreamPair duo = MakePair(net, 0x331332ULL, config);
  duo.a->SetTimeout(0, 100);
  duo.b->SetTimeout(0, 0);
  std::vector<std::uint8_t> payload(64 * 1024, 0x5A);
  const Status status = duo.a->Send(MakeSpan(payload.data(), payload.size()));
  CHECK(status == Status::Timeout);
}

TEST(udp_stream_delivers_one_megabyte_under_loss_and_reorder) {
  FakeClock clock;
  VirtualNet net(clock);
  net.SetLoss(0.05, 20261204);
  net.SetReorderMs(20);

  UdpStreamConfig config;
  StreamPair duo = MakePair(net, 0x1122334455667788ULL, config);
  CHECK(duo.a != nullptr);
  CHECK(duo.b != nullptr);

  constexpr std::size_t kTotal = 1024 * 1024;
  const nycdesk::test::TransferOutcome result =
      TransferBytes(duo.a.get(), duo.b.get(), kTotal, 4096);

  std::printf("    [udp_stream] 1MiB: received=%zu verified=%d stalls=%u segments_tx=%llu rx=%llu "
              "retx=%llu rto_fires=%llu fast_retx=%llu ooo=%llu dup=%llu net_dropped=%llu reordered=%llu\n",
              result.received, result.verified ? 1 : 0, result.stalls,
              static_cast<unsigned long long>(duo.a->stats().segments_sent),
              static_cast<unsigned long long>(duo.b->stats().segments_received),
              static_cast<unsigned long long>(duo.a->stats().segments_retransmitted),
              static_cast<unsigned long long>(duo.a->stats().rto_fires),
              static_cast<unsigned long long>(duo.a->stats().fast_retransmits),
              static_cast<unsigned long long>(duo.b->stats().out_of_order_buffered),
              static_cast<unsigned long long>(duo.b->stats().duplicates_dropped),
              static_cast<unsigned long long>(net.dropped()),
              static_cast<unsigned long long>(net.reordered()));

  CHECK_EQ(result.received, kTotal);
  CHECK(result.verified);
  if (!result.verified) {
    std::printf("    第一个错误字节在 offset=%zu\n", result.first_bad_offset);
  }
  // 丢包必须真的发生过，否则这条用例证明不了任何东西（"没丢包时能传对"是废话）。
  CHECK(net.dropped() > 0);
  CHECK(duo.a->stats().segments_retransmitted > 0);
}

// 票不对的数据报一律丢弃：否则上一次会话的重传会打乱新会话的序号。
TEST(udp_stream_rejects_foreign_ticket) {
  FakeClock clock;
  VirtualNet net(clock);
  UdpStreamConfig config;
  // 这里不复用 MakePair：需要用**b 自己的内网地址**当陌生包的投递目标
  // （UdpStreamSocket::peer() 给的是对端地址，拿它当目标等于"往自己那边发"）。
  auto socket_a = net.AddHostSocket(nullptr, "foreign-a");
  auto socket_b = net.AddHostSocket(nullptr, "foreign-b");
  const UdpAddress address_a = net.AddressOf(socket_a.get());
  const UdpAddress address_b = net.AddressOf(socket_b.get());
  auto receiver = MakeUdpStreamSocket(std::move(socket_b), address_a, 0xABCDULL, config, net.clock());
  receiver->SetTimeout(5, 5);

  auto outsider_socket = net.AddHostSocket(nullptr, "outsider");
  auto outsider = MakeUdpStreamSocket(std::move(outsider_socket), address_b, 0xDEADULL, config,
                                      net.clock());
  outsider->SetTimeout(5, 5);
  const std::uint8_t junk[32] = {0xAA, 0xBB, 0xCC};
  outsider->Send(MakeSpan(junk, sizeof(junk)));  // 票不同 → 全部被判为陌生包

  std::vector<std::uint8_t> buffer(64);
  std::size_t got = 1;
  for (int round = 0; round < 8; ++round) {
    receiver->Recv(buffer.data(), buffer.size(), &got);
  }
  std::printf("    [foreign] outsider_sent=%llu net_delivered=%llu net_dropped=%llu "
              "receiver_datagrams=%llu foreign=%llu\n",
              static_cast<unsigned long long>(outsider->stats().segments_sent),
              static_cast<unsigned long long>(net.delivered()),
              static_cast<unsigned long long>(net.dropped()),
              static_cast<unsigned long long>(receiver->stats().segments_received),
              static_cast<unsigned long long>(receiver->stats().foreign_datagrams));
  CHECK_EQ(got, 0u);
  CHECK(receiver->stats().foreign_datagrams > 0);
  CHECK_EQ(receiver->stats().duplicates_dropped, 0u);
}

// 反向首包：打通之后**由对端先发**，另一端必须能收到。
//
// NYCD-158 判据里撞到过：正向首包 300ms 就到，反向首包 20000 轮才到（第二、三轮又正常）。
// 这条用例把那个现象缩小到可靠流这一层，用来判断它是流状态机的问题还是夹具的问题。
TEST(udp_stream_reverse_first_packet_is_delivered) {
  FakeClock clock;
  VirtualNet net(clock);
  net.SetBaseDelayMs(300);
  UdpStreamConfig config;
  StreamPair duo = MakePair(net, 0x515151ULL, config);
  auto& stream_a = duo.a;
  auto& stream_b = duo.b;
  CHECK(stream_a != nullptr && stream_b != nullptr);
  stream_a->SetTimeout(0, 0);
  stream_b->SetTimeout(0, 0);

  // 反向：**b 先发**，a 收。
  std::size_t accepted = 0;
  const std::uint8_t first[4] = {1, 2, 3, 4};
  CHECK(nycdesk::IsOk(stream_b->SendSome(nycdesk::MakeSpan(first, sizeof(first)), &accepted)));
  std::vector<std::uint8_t> buffer(64);
  std::size_t got = 0;
  int iters = 0;
  for (; iters < 2000; ++iters) {
    (void)stream_a->SendSome(nycdesk::MakeSpan(nullptr, 0), &accepted);
    (void)stream_b->SendSome(nycdesk::MakeSpan(nullptr, 0), &accepted);
    clock.AdvanceMs(1);
    got = 0;
    if (stream_a->Recv(buffer.data(), buffer.size(), &got) == Status::Ok && got == sizeof(first)) {
      break;
    }
  }
  std::printf("    [reverse first] iters=%d received=%zu a_stats=%llu/%llu b_stats=%llu/%llu%c",
              iters, got, static_cast<unsigned long long>(stream_a->stats().segments_sent),
              static_cast<unsigned long long>(stream_a->stats().segments_received),
              static_cast<unsigned long long>(stream_b->stats().segments_sent),
              static_cast<unsigned long long>(stream_b->stats().segments_received),
              static_cast<char>(10));
  CHECK_EQ(got, sizeof(first));
  CHECK(iters < 700);  // 300ms 单向 → 600ms 往返，700 轮是"真的到了"而不是"等到了上限"
}

// 纯确认包不占序号：一端**先回确认、后发数据**时，对端必须仍能收到它的第一片。
//
// 根因（NYCD-158，2026-12-05）：发包侧用 `SendDatagram(nullptr, 0, now)` 发确认，seq 字段
// 走缺省 0；接收侧以前不看载荷长度就按 seq 记，于是一条**确认包被当成"seq 0 的空片"**，
// `recv_next_` 从 0 跳到 1，而对端真正的第一片（seq 0）随后到达时被判成重复丢掉 ——
// 字节流整体错位、**且不报错**（TLS 上表现为握手解不出来，或等一个永远不来的片）。
// 触发条件恰好是"先收到对方的确认，才轮到对方发数据"，也就是现实里的回显/心跳/ACK 顺序。
//
// 为什么以前的用例没发现：既有用例（`TransferBytes`、1 MiB 搬运）都是**两端从第 0 毫秒
// 同时发数据**，seq 0 总在对方的确认之前落地，于是这个错位永远轮不到发生。
//
// 红过的方式（原文在 reports/NYCD-158.md §6.2）：把 `payload_size == 0 → return` 那段删掉，
// 本用例反向那一步 `iters=3000 got=0`（上限跑满仍收不到），p2p_wiring 的 `warmup_rtt_ms`
// 从 600 变成 20300 且 `warmup_ok=0`。
TEST(udp_stream_ack_before_first_data_keeps_sequence) {
  FakeClock clock;
  VirtualNet net(clock);
  net.SetBaseDelayMs(300);
  UdpStreamConfig config;
  StreamPair duo = MakePair(net, 0x616161ULL, config);
  CHECK(duo.a != nullptr && duo.b != nullptr);
  duo.a->SetTimeout(0, 0);
  duo.b->SetTimeout(0, 0);

  // 一步：from 发 4 字节，to 收到就停（此时 to 已经回过一条确认，而它自己还没发过数据）。
  const auto one_way = [&](UdpStreamSocket& from, UdpStreamSocket& to, std::uint8_t value,
                           const char* tag) {
    std::size_t accepted = 0;
    const std::uint8_t payload[4] = {value, value, value, value};
    CHECK(nycdesk::IsOk(from.SendSome(nycdesk::MakeSpan(payload, sizeof(payload)), &accepted)));
    std::vector<std::uint8_t> buffer(64);
    std::size_t got = 0;
    int iters = 0;
    for (; iters < 900; ++iters) {
      (void)from.SendSome(nycdesk::MakeSpan(nullptr, 0), &accepted);
      (void)to.SendSome(nycdesk::MakeSpan(nullptr, 0), &accepted);
      clock.AdvanceMs(1);
      got = 0;
      if (to.Recv(buffer.data(), buffer.size(), &got) == Status::Ok && got == sizeof(payload)) {
        break;
      }
    }
    std::printf("    [%s] iters=%d got=%zu waiting_for=%u%c", tag, iters, got,
                to.stats().rx_waiting_for, static_cast<char>(10));
    return got == sizeof(payload);
  };
  CHECK(one_way(*duo.a, *duo.b, 1, "a->b"));
  CHECK(one_way(*duo.b, *duo.a, 2, "b->a"));
}

// 打洞探测包落到**可靠流**上时必须被应答（NYCD-250）。
//
// 为什么这一条是根因判据：先判出"打通"的那一端立刻把 socket 交给这条流，而另一端还差
// 一条 ack 才能宣布成功（kAcksForPunched=2）。它此后发出的探测只会落到这条流上；流若把
// 它当外来包丢掉，对端就永远凑不满 —— CI 原文就是「本端 p2p_path=udp_punched，对端
// 收到 2 个探测 / 1 个 ack → 打洞超时」。窗口开多大都治不了，只有流肯回 ack 才能破局。
//
// 两条反证同样是判据：换票据的探测不回（否则任何扫描器都能让我们替它保持 NAT 打开）；
// 同票据的 ack 只吞不回（否则两端会互相回 ack，打成一圈）。
TEST(udp_stream_answers_punch_probe_with_our_ticket) {
  using nycdesk::transport::DecodePunchDatagram;
  using nycdesk::transport::EncodePunchDatagram;
  using nycdesk::transport::kPunchDatagramBytes;
  using nycdesk::transport::kPunchKindAck;
  using nycdesk::transport::kPunchKindProbe;
  using nycdesk::transport::PunchDatagram;

  FakeClock clock;
  VirtualNet net(clock);
  constexpr std::uint64_t kTicket = 0x250250ULL;
  const UdpStreamConfig config;

  UdpHost stream_host = MakeUdpHost(net, nullptr, "stream");
  UdpHost prober = MakeUdpHost(net, nullptr, "prober");
  std::unique_ptr<UdpStreamSocket> stream =
      MakeUdpStreamSocket(std::move(stream_host.socket), prober.inner, kTicket, config, net.clock());
  stream->SetTimeout(5, 5);

  std::uint8_t packet[kPunchDatagramBytes] = {0};
  EncodePunchDatagram(kPunchKindProbe, 7, kTicket, packet);
  CHECK(nycdesk::IsOk(prober.socket->SendTo(stream_host.inner, MakeSpan(packet, sizeof(packet)))));
  stream->PumpFirstBytes(0);

  std::uint8_t reply[64] = {0};
  std::size_t got = 0;
  UdpAddress from{};
  CHECK(nycdesk::IsOk(prober.socket->RecvFrom(reply, sizeof(reply), &got, &from, 0)));
  PunchDatagram decoded{};
  CHECK(DecodePunchDatagram(reply, got, &decoded));
  CHECK_EQ(decoded.kind, kPunchKindAck);
  CHECK_EQ(decoded.token, 7);  // token 原样回带：对端靠它算 RTT
  CHECK(decoded.ticket == kTicket);
  CHECK_EQ(stream->stats().punch_probes_answered, 1u);
  // 它不是业务字节：交付路径一次都不该把它交出去。
  std::vector<std::uint8_t> buffer(32);
  std::size_t delivered = 1;
  stream->Recv(buffer.data(), buffer.size(), &delivered);
  CHECK_EQ(delivered, 0u);

  // 反证 1：换票据的探测不回 ack，且仍记为外来包。
  const std::uint64_t foreign_before = stream->stats().foreign_datagrams;
  EncodePunchDatagram(kPunchKindProbe, 9, 0xBADULL, packet);
  CHECK(nycdesk::IsOk(prober.socket->SendTo(stream_host.inner, MakeSpan(packet, sizeof(packet)))));
  stream->PumpFirstBytes(0);
  got = 0;
  (void)prober.socket->RecvFrom(reply, sizeof(reply), &got, &from, 0);
  CHECK_EQ(got, 0u);
  CHECK(stream->stats().foreign_datagrams > foreign_before);

  // 反证 2：同票据的 ack 吞掉但不回。
  EncodePunchDatagram(kPunchKindAck, 11, kTicket, packet);
  CHECK(nycdesk::IsOk(prober.socket->SendTo(stream_host.inner, MakeSpan(packet, sizeof(packet)))));
  stream->PumpFirstBytes(0);
  got = 0;
  (void)prober.socket->RecvFrom(reply, sizeof(reply), &got, &from, 0);
  CHECK_EQ(got, 0u);
  CHECK_EQ(stream->stats().punch_probes_answered, 1u);
}
