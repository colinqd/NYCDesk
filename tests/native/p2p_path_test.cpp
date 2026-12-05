// 会话路径（UDP 这一级）的证据：打洞成功交出通道；失败必须**给出可读原因并明确要求回退**。
//
// 这一条钉的是任务书里那条纪律："打洞失败不许静默成直连超时"。旧行为（第一版实现）是
// 打洞失败后直接拿一个没打通的通道去做 TLS 握手，于是用户看到的是一句
// `handshake timeout`，而真正的原因是"NAT 把入站全过滤了"。现在的原因里既有打洞这一级
// 的失败（几轮、几个包），也有下一步去哪。

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/session/p2p_path.hpp"
#include "udp_nat_sim.hpp"

namespace {

using nycdesk::FakeClock;
using nycdesk::session::OpenUdpPath;
using nycdesk::session::PathFailure;
using nycdesk::session::UdpPathRequest;
using nycdesk::session::UdpPathResult;
using nycdesk::test::NatKind;
using nycdesk::test::SimNat;
using nycdesk::test::VirtualNet;
using nycdesk::transport::PunchPeer;
using nycdesk::transport::UdpAddress;

UdpAddress StunServer() {
  UdpAddress address;
  std::snprintf(address.host, sizeof(address.host), "198.51.100.1");
  address.port = 3478;
  return address;
}

// 把"STUN 探测之后"的公网映射建出来（TranslateOutbound 的副作用就是建映射）。
UdpAddress ObservedOf(SimNat* nat, const UdpAddress& inner) {
  return nat->TranslateOutbound(inner, StunServer());
}

}  // namespace

// 绿：这一级打通时交出通道（TakeStream 走的是可靠流那条路）。
//
// 这里让对端地址指向**自己**：本机回环上打洞同样成立（发给自己的探测会被自己收到、
// 回 ack），所以这条能在不起第二个进程的前提下把"成功分支"整条跑通。
// 真正的跨 NAT 打通由 udp_punch_cone_to_cone_establishes_stream 覆盖（含 64 KiB 传输）。
TEST(p2p_path_udp_returns_stream_when_punched) {
  FakeClock clock;
  VirtualNet net(clock);
  SimNat* nat = net.AddNat(NatKind::kCone);
  auto socket = net.AddHostSocket(nat, "path-self");
  const UdpAddress inner = net.AddressOf(socket.get());

  UdpPathRequest request;
  request.socket = std::move(socket);
  request.peer.observed = ObservedOf(nat, inner);
  request.peer.supports = true;
  request.ticket = 0x5151515151515151ULL;

  std::vector<std::string> logs;
  UdpPathResult result = OpenUdpPath(
      std::move(request), clock, [&logs](std::string_view line) { logs.emplace_back(line); });
  std::printf("    [p2p_path punched] punched=%d reason=%s log0=%s\n", result.punched ? 1 : 0,
              result.reason.c_str(), logs.empty() ? "(none)" : logs.front().c_str());
  CHECK(result.punched);
  CHECK(result.stream != nullptr);
  CHECK(!result.fallback_required);
  CHECK(result.reason.find("打洞成功") != std::string::npos);
  CHECK(!logs.empty());
  CHECK(logs.front().find("p2p_path=udp_punched") == 0);
}

// 红 → 绿：入站被完全过滤时，3 秒拿到的是一句人话 + 明确的回退要求。
TEST(p2p_path_udp_failure_is_readable_and_requests_fallback) {
  FakeClock clock;
  VirtualNet net(clock);
  SimNat* nat = net.AddNat(NatKind::kBlocked);
  auto socket = net.AddHostSocket(nat, "path-blocked");
  const UdpAddress inner = net.AddressOf(socket.get());

  UdpPathRequest request;
  request.socket = std::move(socket);
  request.peer.observed = ObservedOf(nat, inner);  // 指向自己：没有任何路径能打进来
  request.peer.supports = true;
  request.ticket = 7;

  std::vector<std::string> logs;
  const UdpPathResult result = OpenUdpPath(
      std::move(request), clock, [&logs](std::string_view line) { logs.emplace_back(line); });
  std::printf("    [p2p_path failed] failure=%d fallback=%d reason=%s\n",
              static_cast<int>(result.failure), result.fallback_required ? 1 : 0,
              result.reason.c_str());
  CHECK(!result.punched);
  CHECK(result.stream == nullptr);
  CHECK(result.failure == PathFailure::kPunchFailed);
  CHECK(result.fallback_required);
  CHECK(result.reason.find("打洞超时") != std::string::npos);
  CHECK(result.reason.find("走下一级") != std::string::npos);
  // 预算必须真的用满 3 秒：2 秒就把用户丢给中继，会比中继本身的延迟更难受。
  CHECK(clock.NowUs() / 1000 >= 3000);
}

TEST(p2p_path_reports_unavailable_socket_without_waiting) {
  FakeClock clock;
  UdpPathRequest request;  // socket 为空：本端打洞能力不可用
  request.peer.supports = true;
  const UdpPathResult result = OpenUdpPath(std::move(request), clock);
  CHECK(!result.punched);
  CHECK(result.failure == PathFailure::kSocketUnavailable);
  CHECK(result.fallback_required);
  CHECK(result.reason.find("走下一级") != std::string::npos);
  CHECK_EQ(clock.NowUs(), 0u);  // 不可用要立刻说，不许等 3 秒
}
