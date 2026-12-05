// 可靠有序 UDP 字节流（udp_stream.hpp）的证据：丢包 + 乱序下 1 MiB 一个字节不差。
//
// 为什么这条必须存在（它是本任务"绿"的核心）：会话 TLS 建立在这条流上，而 TLS 记录层
// 假设"读到的字节是按序、不丢、不重的"。UDP 上这三条一条都不成立。没有重传/SACK/退避的那
// 一版在 5% 丢包下**永远卡在第一片**（红实验原文见 reports/NYCD-147.md §红实验），
// 表现是握手 Recv 一直 Timeout，而不是任何可读的报错。

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/transport/udp_stream.hpp"
#include "udp_nat_sim.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::FakeClock;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::transport::MakeUdpStreamSocket;
using nycdesk::transport::UdpAddress;
using nycdesk::transport::UdpStreamConfig;
using nycdesk::transport::UdpStreamSocket;
using nycdesk::transport::UdpStreamStats;
using nycdesk::test::VirtualNet;

// 确定性的载荷：第 i 个字节 = (i*31 + (i>>8)*7 + 0x5A) & 0xFF。
// 用算式而不是随机数：测试失败时要能一眼看出"第几个字节开始不对"。
std::uint8_t PatternAt(std::size_t index) {
  return static_cast<std::uint8_t>(((index * 31u) + ((index >> 8) * 7u) + 0x5A) & 0xFF);
}

struct StreamPair {
  std::unique_ptr<UdpStreamSocket> a;
  std::unique_ptr<UdpStreamSocket> b;
};

// 在虚拟网络上建一对可靠流（直连，没有 NAT：这一条验的是可靠层，不是打洞）。
StreamPair MakePair(VirtualNet& net, std::uint64_t ticket, const UdpStreamConfig& config) {
  auto socket_a = net.AddHostSocket(nullptr, "stream-a");
  auto socket_b = net.AddHostSocket(nullptr, "stream-b");
  const UdpAddress address_a = net.AddressOf(socket_a.get());
  const UdpAddress address_b = net.AddressOf(socket_b.get());
  StreamPair pair;
  pair.a = MakeUdpStreamSocket(std::move(socket_a), address_b, ticket, config, net.clock());
  pair.b = MakeUdpStreamSocket(std::move(socket_b), address_a, ticket, config, net.clock());
  pair.a->SetTimeout(50, 50);
  pair.b->SetTimeout(50, 50);
  return pair;
}

// 单线程驱动：A 发、B 收。返回收到的字节数；stalls 记录"连续多少轮没有任何进展"。
struct TransferResult {
  std::size_t received{0};
  bool verified{true};
  std::size_t first_bad_offset{0};
  std::uint32_t stalls{0};
  UdpStreamStats stats{};
};

TransferResult Transfer(UdpStreamSocket* sender, UdpStreamSocket* receiver, std::size_t total) {
  TransferResult result;
  std::vector<std::uint8_t> chunk(4096);
  std::vector<std::uint8_t> read_buffer(4096);
  std::size_t sent = 0;
  std::uint32_t idle_rounds = 0;
  while (result.received < total) {
    bool progressed = false;
    if (sent < total) {
      const std::size_t want = std::min(chunk.size(), total - sent);
      // 载荷必须按**全局偏移**生成：每块都从 offset 0 开始填，会让"内容对不上"看起来像协议错。
      for (std::size_t index = 0; index < want; ++index) {
        chunk[index] = PatternAt(sent + index);
      }
      std::size_t accepted = 0;
      const Status status = sender->SendSome(MakeSpan(chunk.data(), want), &accepted);
      if (status == Status::Ok || status == Status::Busy) {
        sent += accepted;
        progressed = progressed || accepted > 0;
      }
    }
    // 驱动发送侧一次（空载荷 = 纯 tick）：生产里两端各有自己的循环，单线程测试里必须
    // 显式推它，否则"数据发完之后丢的那片永远没人重传"——那是测试脚手架的假死锁。
    std::size_t tick = 0;
    sender->SendSome(MakeSpan(nullptr, 0), &tick);
    std::size_t got = 0;
    const Status read = receiver->Recv(read_buffer.data(), read_buffer.size(), &got);
    if (read == Status::Ok && got > 0) {
      for (std::size_t index = 0; index < got; ++index) {
        const std::size_t offset = result.received + index;
        if (offset >= total) {
          break;
        }
        if (result.verified && read_buffer[index] != PatternAt(offset)) {
          result.verified = false;
          result.first_bad_offset = offset;
        }
      }
      result.received += got;
      progressed = true;
    }
    if (progressed) {
      idle_rounds = 0;
    } else if (++idle_rounds > 200) {
      // 200 轮没有任何进展 = 卡死。把"卡在第几片、重传了几次"带出去，别让它变成静默超时。
      result.stalls = idle_rounds;
      break;
    }
  }
  result.stats = receiver->stats();
  return result;
}

}  // namespace

// 绿：5% 丢包 + 0~20ms 乱序下，1 MiB 按序、逐字节正确送达。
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
  const TransferResult result = Transfer(duo.a.get(), duo.b.get(), kTotal);

  std::printf("    [udp_stream] 1MiB: received=%zu verified=%d stalls=%u segments_tx=%llu rx=%llu "
              "retx=%llu rto_fires=%llu fast_retx=%llu ooo=%llu dup=%llu net_dropped=%llu reordered=%llu\n",
              result.received, result.verified ? 1 : 0, result.stalls,
              static_cast<unsigned long long>(duo.a->stats().segments_sent),
              static_cast<unsigned long long>(result.stats.segments_received),
              static_cast<unsigned long long>(duo.a->stats().segments_retransmitted),
              static_cast<unsigned long long>(duo.a->stats().rto_fires),
              static_cast<unsigned long long>(duo.a->stats().fast_retransmits),
              static_cast<unsigned long long>(result.stats.out_of_order_buffered),
              static_cast<unsigned long long>(result.stats.duplicates_dropped),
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
