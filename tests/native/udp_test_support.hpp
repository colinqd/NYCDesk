// UDP 打洞相关用例的公共夹具：用户态 NAT、STUN 探测的"事后映射"、双端驱动与字节搬运。
//
// 为什么必须有这一份（而不是每个用例各写一遍）：dup 门禁是比例制，点击它的不是"多写代码"
// 而是"同一段 setup 被贴三遍"。这三条用例的 setup 完全同构（建 NAT → 建机器 → 建映射），
// 差别只在 NAT 类型与字节数，所以公共段只能有一处。

#ifndef NYCDESK_TESTS_UDP_TEST_SUPPORT_HPP_
#define NYCDESK_TESTS_UDP_TEST_SUPPORT_HPP_

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "nycdesk/transport/udp_punch.hpp"
#include "nycdesk/transport/udp_socket.hpp"
#include "nycdesk/transport/udp_stream.hpp"
#include "udp_nat_sim.hpp"

namespace nycdesk {
namespace test {

// 一台"机器"：它的 socket、内网地址、以及 STUN 探测之后 NAT 给它的公网映射。
struct UdpHost {
  std::unique_ptr<transport::UdpSocket> socket;
  transport::UdpAddress inner;
  transport::UdpAddress observed;
};

// 测试里固定的 STUN 服务器地址（与生产 3478 同端口，便于一眼对上）。
inline transport::UdpAddress TestStunServer() {
  transport::UdpAddress address;
  std::snprintf(address.host, sizeof(address.host), "198.51.100.1");
  address.port = 3478;
  return address;
}

// 建一台机器并模拟它先向 STUN 发过包：TranslateOutbound 的副作用就是建映射，
// 与真实 STUN 请求建立映射是同一件事（不是"假装探测过"）。
inline UdpHost MakeUdpHost(VirtualNet& net, SimNat* nat, const char* label) {
  UdpHost host;
  host.socket = net.AddHostSocket(nat, label);
  host.inner = net.AddressOf(host.socket.get());
  if (nat != nullptr) {
    host.observed = nat->TranslateOutbound(host.inner, TestStunServer());
  }
  return host;
}

// 交替推进两端，直到**都**打完（或任一端失败 / 预算用尽）。
// 必须两端都打完才算成功：只有一端 Punched 时另一端还没建起通道，那种情况下
// 拿半个打洞去传数据是假绿。Step(5) 在空轮询时推进 FakeClock 5ms，即"真实等待"的建模。
inline transport::PunchState DrivePunch(transport::UdpPuncher* a, transport::UdpPuncher* b,
                                        VirtualNet& net, std::uint32_t budget_ms) {
  using transport::PunchState;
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

// 确定性的载荷：第 i 个字节由算式给出，失败时能一眼看出"第几个字节开始不对"。
inline std::uint8_t PayloadByte(std::size_t index) {
  return static_cast<std::uint8_t>((index * 13u + 7u) & 0xFF);
}

// 一次搬运的结果。"卡在第几片"与"第一个坏字节在哪"是这类用例唯一有用的两个数字。
struct TransferOutcome {
  std::size_t received{0};
  bool verified{true};
  std::size_t first_bad_offset{0};
  std::uint32_t stalls{0};  // 连续多少轮毫无进展（>200 视为卡死）
};

// 把 total 个字节按序推过一对可靠流。单线程驱动两端：先发一块，再 tick 一次发送侧
// （重传只发生在发送侧，生产里两端各有自己的循环，测试里必须显式推它，否则
// "数据发完之后丢的那一片永远没人重传"会变成测试脚手架的假死锁）。
inline TransferOutcome TransferBytes(transport::UdpStreamSocket* sender,
                                     transport::UdpStreamSocket* receiver, std::size_t total,
                                     std::size_t chunk_bytes) {
  using nycdesk::MakeSpan;
  using nycdesk::Status;
  TransferOutcome outcome;
  sender->SetTimeout(50, 50);
  receiver->SetTimeout(50, 50);
  std::vector<std::uint8_t> chunk(chunk_bytes);
  std::vector<std::uint8_t> buffer(chunk_bytes);
  std::size_t sent = 0;
  std::uint32_t idle_rounds = 0;
  while (outcome.received < total) {
    bool progressed = false;
    if (sent < total) {
      const std::size_t want = std::min(chunk.size(), total - sent);
      for (std::size_t index = 0; index < want; ++index) {
        chunk[index] = PayloadByte(sent + index);
      }
      std::size_t accepted = 0;
      const Status status = sender->SendSome(MakeSpan(chunk.data(), want), &accepted);
      if (status == Status::Ok || status == Status::Busy) {
        sent += accepted;
        progressed = progressed || accepted > 0;
      }
    }
    std::size_t tick = 0;
    sender->SendSome(MakeSpan(nullptr, 0), &tick);
    std::size_t got = 0;
    if (receiver->Recv(buffer.data(), buffer.size(), &got) == Status::Ok && got > 0) {
      for (std::size_t index = 0; index < got; ++index) {
        const std::size_t offset = outcome.received + index;
        if (offset < total && outcome.verified && buffer[index] != PayloadByte(offset)) {
          outcome.verified = false;
          outcome.first_bad_offset = offset;
        }
      }
      outcome.received += got;
      progressed = true;
    }
    if (progressed) {
      idle_rounds = 0;
    } else if (++idle_rounds > 200) {
      outcome.stalls = idle_rounds;
      break;
    }
  }
  return outcome;
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_UDP_TEST_SUPPORT_HPP_
