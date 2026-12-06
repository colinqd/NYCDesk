// 打洞接线的判据（NYCD-158）：接线顺序、失败必须带 reason 回退、以及**可量化的延迟**。
//
// 这一条要回答的问题只有一个：把用户现场的链路成本（单向 300ms、1% 丢包）摆进夹具之后，
// 走打洞出来的那条路的输入往返是不是显著小于走中继的那条。用户原话是「延迟太高 鼠标延迟
// 更高 无法使用」，面板上 894ms —— 判据必须能把这句话变成数字，否则修完了没人知道修好了没有。
//
// 红过的方式记在每个用例上方；夹具（用户态 NAT / 双端驱动）在 udp_test_support.hpp。

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/hex.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/session/p2p_wiring.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/udp_stream.hpp"
#include "udp_nat_sim.hpp"
#include "udp_test_support.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::FakeClock;
using nycdesk::Status;
using nycdesk::protocol::NatMapping;
using nycdesk::protocol::PunchEndpoint;
using nycdesk::protocol::SignalingPunchOffer;
using nycdesk::protocol::SignalingPunchReply;
using nycdesk::session::PunchAttempt;
using nycdesk::session::PunchExchange;
using nycdesk::session::PunchOutcome;
using nycdesk::session::PunchRole;
using nycdesk::session::PunchWiringConfig;
using nycdesk::session::RunPunchExchange;
using nycdesk::session::BuildStunCandidates;
using nycdesk::session::ProbeStunChain;
using nycdesk::session::StunChainResult;
using nycdesk::session::ToPunchPeer;
using nycdesk::session::MakePunchEndpoint;
using nycdesk::transport::UdpAddress;
using nycdesk::test::NatKind;
using nycdesk::test::SimNat;
using nycdesk::test::VirtualNet;

// 用户现场的链路成本：300ms 单向、1% 丢包。这两个数字决定了下面每一条阈值的来历。
constexpr std::uint32_t kOneWayMs = 300;
constexpr std::uint32_t kPunchedBudgetMs = 300 * 2 + 50;  // 判据上界：注入 RTT×1.2 + 50 = 770

// 地址构造直接用夹具那一份（udp_nat_sim 的 detail::MakeAddress）：同一个算式写两遍
// 是 dup 门禁里最容易被漏掉的一类重复（它不叫"重复"，它叫"顺手"）。
UdpAddress PbxAddress(const char* host, std::uint16_t port) {
  return nycdesk::test::detail::MakeAddress(host, port);
}

std::string Text(const UdpAddress& address) {
  char buffer[96] = {0};
  std::snprintf(buffer, sizeof(buffer), "%s:%u", address.host, static_cast<unsigned>(address.port));
  return buffer;
}

// 信令替身：两端各一个实例，共享同一个 Rendezvous。
//
// 为什么用替身而不是起真信令服务：这一段要钉的是"谁在什么顺序上做什么"（被控端等 offer、
// 控制端先提交、两端都拿到对端端点才动手），而不是 NDJSON 编解码 —— 后者由 Go 侧
// registry/punch_test.go 与 codec 用例覆盖。用它换来的是确定性：没有真端口、没有 TLS、没有等待。
struct Rendezvous {
  std::mutex mu;
  std::condition_variable cv;
  PunchEndpoint endpoints[2];
  bool submitted[2]{false, false};
  std::atomic<int> socket_opens{0};
};

class RendezvousExchange final : public PunchExchange {
 public:
  RendezvousExchange(std::shared_ptr<Rendezvous> rv, int side) : rv_(std::move(rv)), side_(side) {}

  Status WaitPeerOffer(SignalingPunchOffer* out, std::uint32_t timeout_ms) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    std::unique_lock<std::mutex> lock(rv_->mu);
    const int other = 1 - side_;
    if (!rv_->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                          [&] { return rv_->submitted[other]; })) {
      return Status::Timeout;
    }
    out->session_id = "sess-158";
    out->endpoint = rv_->endpoints[other];
    return Status::Ok;
  }

  Status SubmitSelf(const SignalingPunchOffer& self, SignalingPunchReply* reply,
                    std::uint32_t /*timeout_ms*/) override {
    if (reply == nullptr) {
      return Status::InvalidArgument;
    }
    std::lock_guard<std::mutex> lock(rv_->mu);
    rv_->endpoints[side_] = self.endpoint;
    rv_->submitted[side_] = true;
    const int other = 1 - side_;
    reply->session_id = self.session_id;
    reply->matched = rv_->submitted[other];
    if (reply->matched) {
      reply->peer = rv_->endpoints[other];
    }
    rv_->cv.notify_all();
    return Status::Ok;
  }

 private:
  std::shared_ptr<Rendezvous> rv_;
  int side_;
};

// 两端必须**同时**推进打洞（阻塞版一次只推进一端，两端在同一线程里必然互相等死），
// 所以这里把两端的请求攒齐，再由**后到的那个调用方**用 DrivePunch 一起推。
// 生产里两端各在自己的循环里推进，效果等价；这里只是把"两个循环"折进一个线程。
struct DeferredPunch {
  std::mutex mu;
  std::condition_variable cv;
  int arrived{0};
  bool driven{false};
  nycdesk::session::UdpPathRequest requests[2];
  nycdesk::session::UdpPathResult results[2];
};

nycdesk::session::UdpPathResult DeferredRunner(std::shared_ptr<DeferredPunch> state,
                                               VirtualNet* net, std::uint32_t budget_ms,
                                               nycdesk::session::UdpPathRequest request,
                                               nycdesk::Clock& clock,
                                               const std::function<void(std::string_view)>& log) {
  int slot = 0;
  {
    std::unique_lock<std::mutex> lock(state->mu);
    slot = state->arrived++;
    state->requests[slot] = std::move(request);
    state->cv.notify_all();
    if (slot == 0) {
      state->cv.wait(lock, [&] { return state->driven; });
      return std::move(state->results[0]);
    }
    state->cv.wait(lock, [&] { return state->arrived >= 2; });
  }

  auto first = nycdesk::transport::MakeUdpPuncher(std::move(state->requests[0].socket),
                                                  state->requests[0].peer, state->requests[0].ticket,
                                                  state->requests[0].punch, clock);
  auto second = nycdesk::transport::MakeUdpPuncher(std::move(state->requests[1].socket),
                                                   state->requests[1].peer, state->requests[1].ticket,
                                                   state->requests[1].punch, clock);
  const auto punched = nycdesk::test::DrivePunch(first.get(), second.get(), *net, budget_ms);
  nycdesk::session::UdpPathResult out[2];
  for (int index = 0; index < 2; ++index) {
    nycdesk::transport::UdpPuncher* puncher = index == 0 ? first.get() : second.get();
    out[index].stats = puncher->stats();
    if (punched == nycdesk::transport::PunchState::kPunched) {
      out[index].punched = true;
      out[index].stream = puncher->TakeStream(state->requests[index].stream);
      out[index].reason = puncher->reason();
    } else {
      out[index].fallback_required = true;
      out[index].reason = puncher->reason();
    }
  }
  if (log) {
    log(out[0].punched ? "p2p_path=udp_punched" : "p2p_path=udp_failed failure=deferred");
  }
  for (int index = 0; index < 2; ++index) {
    state->results[index] = std::move(out[index]);
  }
  {
    std::lock_guard<std::mutex> lock(state->mu);
    state->driven = true;
  }
  state->cv.notify_all();
  return std::move(state->results[1]);
}

// 一端的所有 IO 注入：工厂把 socket 挂到指定 NAT 后面，STUN 走替身应答。
// 计数器让"根本没开 socket 就回退"可断言（打洞前就失败时不该白开一个端口）。
struct SideWire {
  VirtualNet* net{nullptr};
  SimNat* nat{nullptr};
  const char* label{nullptr};
  std::shared_ptr<Rendezvous> rv;
  std::shared_ptr<DeferredPunch> punch;
  std::uint32_t budget_ms{3000};
};

PunchWiringConfig MakeConfig(const SideWire& wire, const UdpAddress& stun_server) {
  PunchWiringConfig config;
  config.session_id = "sess-158";
  config.stun_server = stun_server;
  config.stun_timeout_ms = 1200;
  config.peer_wait_ms = 2000;
  config.punch.timeout_ms = 3000;
  config.open_socket = [&wire](std::uint16_t /*bind_port*/) -> std::unique_ptr<nycdesk::transport::UdpSocket> {
    ++wire.rv->socket_opens;
    return wire.net->AddHostSocket(wire.nat, wire.label);
  };
  VirtualNet* net = wire.net;
  const std::uint32_t budget = wire.budget_ms;
  std::shared_ptr<DeferredPunch> state = wire.punch;
  config.run_punch = [net, budget, state](nycdesk::session::UdpPathRequest request,
                                          nycdesk::Clock& clock,
                                          const std::function<void(std::string_view)>& log) {
    return DeferredRunner(state, net, budget, std::move(request), clock, log);
  };
  return config;
}

// 一条用例的全部 IO 注入（net / NAT / 信令替身 / 打洞攒齐器 / 配置）。
// 四条单端用例与 RTT 用例的 setup 完全同构，所以只能有一份（dup 门禁是比例制，
// 吃掉余量的从来不是"多写逻辑"，而是同一段 setup 被贴第四遍）。
struct Harness {
  FakeClock clock;
  VirtualNet net{clock};
  SimNat* nat{nullptr};
  std::shared_ptr<Rendezvous> rv{std::make_shared<Rendezvous>()};
  std::shared_ptr<DeferredPunch> punch{std::make_shared<DeferredPunch>()};
  UdpAddress stun{};

  Harness(NatKind kind, const char* label, bool with_stun = false) {
    nat = net.AddNat(kind);
    if (with_stun) {
      net.EnableStunResponder(true);
      stun = net.AddPublicEndpoint("198.51.100.1", 3478);
      net.AddPublicEndpoint("198.51.100.1", 3479);
    }
    wire_ = SideWire{&net, nat, label, rv, punch, 3000};
  }

  PunchWiringConfig Config() const { return MakeConfig(wire_, stun); }

  SideWire wire_{};
};

// 一次真实的鼠标移动消息：延迟判据量的必须是**会话里真的会过这条路的那些字节**。
std::string MouseMovePayload(std::uint32_t seq) {
  nycdesk::protocol::Input input;
  input.kind = nycdesk::protocol::InputKind::MouseMove;
  input.seq = seq;
  input.x_norm = static_cast<std::uint16_t>(1000 + seq);
  input.y_norm = static_cast<std::uint16_t>(2000 + seq);
  return nycdesk::protocol::EncodeInput(input);
}

// 在这条打洞出来的可靠流上往返一条输入消息，返回**应用层看到的往返毫秒**（假时钟时间）。
//
// 为什么量在可靠流这一层而不是 Channel/TLS 那一层：TLS 记录层是每字节等价的搬运，
// Channel 是分帧与队列，两者都不改变"一个来回要走两段单向延迟"这件事；而它们在假时钟里
// 各有自己的计时口径（一次阻塞读会把假时钟推走 5 秒，量到的就不是链路）。
// 所以这里量的是**这条路径本身**：发一条 → 对端收到并回一条 → 收到回包。
std::uint32_t StreamRoundTripMs(nycdesk::transport::UdpStreamSocket& a,
                                nycdesk::transport::UdpStreamSocket& b, FakeClock& clock,
                                std::uint32_t seq, const std::function<void()>& pump, bool* ok = nullptr) {
  const std::string payload = MouseMovePayload(seq);
  const std::uint64_t start = clock.NowUs() / 1000u;
  const auto span = [](const std::string& text) {
    return nycdesk::MakeSpan(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
  };
  std::size_t accepted = 0;
  const bool sent = nycdesk::IsOk(a.SendSome(span(payload), &accepted)) && accepted == payload.size();
  if (ok != nullptr) {
    *ok = false;
  }
  std::vector<std::uint8_t> buffer(1024);
  const auto pump_sides = [&] {
    (void)a.SendSome(nycdesk::MakeSpan(nullptr, 0), &accepted);
    (void)b.SendSome(nycdesk::MakeSpan(nullptr, 0), &accepted);
    if (pump) {
      pump();
    }
    clock.AdvanceMs(1);
  };
  std::size_t got = 0;
  bool delivered = false;
  for (int guard = 0; guard < 20000 && !delivered; ++guard) {
    pump_sides();
    got = 0;
    if (b.Recv(buffer.data(), buffer.size(), &got) == Status::Ok && got > 0) {
      delivered = true;
    }
  }
  if (!delivered && ok != nullptr) {
    return static_cast<std::uint32_t>(clock.NowUs() / 1000u - start);
  }
  CHECK(delivered);
  CHECK(nycdesk::IsOk(b.SendSome(nycdesk::MakeSpan(buffer.data(), got), &accepted)));
  bool echoed = false;
  for (int guard = 0; guard < 20000 && !echoed; ++guard) {
    pump_sides();
    got = 0;
    if (a.Recv(buffer.data(), buffer.size(), &got) == Status::Ok && got > 0) {
      echoed = true;
    }
  }
  if (ok != nullptr) {
    *ok = sent && echoed;
  } else {
    CHECK(echoed);
  }
  return static_cast<std::uint32_t>(clock.NowUs() / 1000u - start);
}

}  // namespace

// 端点转换必须双向无损：observed / local_addr / local_port / supports / mapping 一个都不能错。
// 红过的方式：把 ToPunchPeer 里的 `peer.mapping = endpoint.mapping` 删掉 → 本用例第二条断言红。
TEST(p2p_wiring_endpoint_maps_both_directions) {
  const PunchEndpoint endpoint =
      MakePunchEndpoint(PbxAddress("0.0.0.0", 48123), PbxAddress("203.0.113.9", 62011),
                        NatMapping::EndpointIndependent, 0x5151ULL, true);
  CHECK_EQ(endpoint.local_port, 48123);
  CHECK_EQ(endpoint.observed_addr, std::string("203.0.113.9"));
  CHECK_EQ(endpoint.observed_port, 62011);
  CHECK_EQ(endpoint.ticket, 0x5151ULL);

  // schema_rev 25：端点自己带本机地址时以它为准，不再借用调用方给的候选地址。
  const auto peer = ToPunchPeer(endpoint, "192.168.110.5");
  CHECK(peer.supports);
  CHECK(peer.mapping == NatMapping::EndpointIndependent);
  CHECK_EQ(peer.observed, PbxAddress("203.0.113.9", 62011));
  // schema_rev 25：端点自带的 local_addr 优于调用方给的候选地址。
  // 三条平写而不用 CHECK_EQ：UdpAddress 的比较失败时 mini_test 只打 <value>，
  // 看不出到底是哪一半错了。
  CHECK(peer.local.valid());
  CHECK(std::strcmp(peer.local.host, "0.0.0.0") == 0);
  CHECK_EQ(peer.local.port, static_cast<std::uint16_t>(48123));
  // 老的 rev 24 对端（不发 local_addr）仍按调用方给的候选地址走，两者都空时 local 为空。
  PunchEndpoint legacy = endpoint;
  legacy.local_addr.clear();
  CHECK_EQ(ToPunchPeer(legacy, "192.168.110.5").local, PbxAddress("192.168.110.5", 48123));
  CHECK(!ToPunchPeer(legacy).local.valid());

  // STUN 没通时：observed 留空但 supports 仍为 true（"不知道自己的公网映射" ≠ "不支持打洞"）。
  const PunchEndpoint blind = MakePunchEndpoint(PbxAddress("0.0.0.0", 40000), UdpAddress{},
                                                NatMapping::Unknown, 9, true);
  CHECK(blind.supports);
  CHECK(blind.observed_addr.empty());
  CHECK(!ToPunchPeer(blind).observed.valid());
}

// 被控端不主动开 UDP：没人来打洞时必须**一个 socket 都不开**，原因写"没人来打"。
// 红过的方式：把 kHost 分支的 "先等 offer" 挪到开 socket 之后 → socket_opens 变 1、本用例红。
TEST(p2p_wiring_host_without_offer_opens_nothing) {
  Harness h(NatKind::kCone, "host-idle");
  PunchWiringConfig config = h.Config();
  config.peer_wait_ms = 50;
  RendezvousExchange exchange(h.rv, 0);

  std::vector<std::string> logs;
  const PunchAttempt attempt = RunPunchExchange(
      PunchRole::kHost, exchange, config, h.clock,
      [&logs](std::string_view line) { logs.emplace_back(line); });
  std::printf("    [no offer] reason=%s\n", attempt.reason.c_str());
  CHECK(attempt.outcome == PunchOutcome::kFallback);
  CHECK(attempt.reason.find("没有收到对端的打洞请求") != std::string::npos);
  CHECK(attempt.reason.find("走下一级") != std::string::npos);
  CHECK_EQ(h.rv->socket_opens.load(), 0);
  CHECK_EQ(h.clock.NowUs(), 0u);  // 不许用"等 3 秒"冒充结论
  CHECK(!logs.empty());
  CHECK(logs.front().find("p2p_path=udp_failed stage=peer") == 0);
}

// 对端明说自己不支持打洞：立刻回退，且原因里必须出现"不支持"，不许变成超时。
// 红过的方式：删掉 `!peer_endpoint.supports` 那段 → 会去开 socket 打满 3 秒再报超时，本用例红。
TEST(p2p_wiring_peer_unsupported_falls_back_without_probing) {
  Harness h(NatKind::kCone, "host-unsupported");
  PunchWiringConfig config = h.Config();
  RendezvousExchange exchange(h.rv, 0);

  {
    std::lock_guard<std::mutex> lock(h.rv->mu);
    h.rv->endpoints[1].supports = false;
    h.rv->submitted[1] = true;
  }
  const PunchAttempt attempt = RunPunchExchange(PunchRole::kHost, exchange, config, h.clock);
  std::printf("    [unsupported] reason=%s\n", attempt.reason.c_str());
  CHECK(attempt.outcome == PunchOutcome::kFallback);
  CHECK(attempt.reason.find("对端不支持 UDP 打洞") != std::string::npos);
  CHECK(attempt.reason.find("连接超时") == std::string::npos);
  CHECK_EQ(h.rv->socket_opens.load(), 0);
}

// 入站被完全过滤（严格防火墙/运营商级过滤）：3 秒预算用尽后必须**带着自己那一级的原因**
// 回退，而且原因里不许出现"连接超时"——那正是用户看到的假象（NYCD-34/NYCD-147 的纪律）。
// 红过的方式：把 RunPunchExchange 里的 `attempt.reason = result.reason` 换成
// "连接超时" → 本用例第 3、4 条断言当场红。
TEST(p2p_wiring_blocked_nat_reports_fallback_reason) {
  // STUN 要有应答，端点才拿得到 observed（否则打洞会在"对端没有可用地址"处立刻收手，
  // 那一条**不是**本用例要钉的"打满 3 秒仍然失败"）。
  Harness h(NatKind::kBlocked, "blocked", true);
  // 自指：把自己的观测地址当对端，入站全被丢 → 打洞必然超时，但不许说成"连接超时"。
  struct EchoExchange final : PunchExchange {
    Status WaitPeerOffer(SignalingPunchOffer* out, std::uint32_t) override {
      if (out == nullptr) {
        return Status::InvalidArgument;
      }
      out->session_id = "sess-158";
      out->endpoint = self;
      return Status::Ok;
    }
    Status SubmitSelf(const SignalingPunchOffer& request, SignalingPunchReply* reply,
                      std::uint32_t) override {
      self = request.endpoint;
      reply->session_id = request.session_id;
      reply->matched = true;
      reply->peer = self;
      return Status::Ok;
    }
    PunchEndpoint self;
  } exchange;
  PunchWiringConfig config = h.Config();
  config.run_punch = nullptr;  // 这一条要的正是真跑那 3 秒（阻塞版）

  std::vector<std::string> logs;
  const PunchAttempt attempt = RunPunchExchange(
      PunchRole::kClient, exchange, config, h.clock,
      [&logs](std::string_view line) { logs.emplace_back(line); });
  std::printf("    [blocked] reason=%s elapsed_ms=%llu\n", attempt.reason.c_str(),
              static_cast<unsigned long long>(h.clock.NowUs() / 1000u));
  CHECK(attempt.outcome == PunchOutcome::kFallback);
  CHECK(attempt.stream == nullptr);
  CHECK(attempt.reason.find("走下一级") != std::string::npos);
  // 原因必须是打洞这一级自己的（"打洞超时"），不许被洗成"连接超时"。
  CHECK(attempt.reason.find("打洞超时") != std::string::npos);
  CHECK(attempt.reason.find("连接超时") == std::string::npos);
  CHECK(h.clock.NowUs() / 1000u >= 3000);  // 预算真的用满了 3 秒（不是提前放弃）
  bool punch_line = false;
  for (const std::string& line : logs) {
    if (line.find("p2p_path=udp_failed failure=") == 0) {
      punch_line = true;
    }
  }
  CHECK(punch_line);
  // STUN 的判定必须进日志：面板/日志里那一行是用户唯一能反馈的东西。
  // 换过目标的形状由下面两条链用例单独钉（这条只钉"行进了日志、且与 attempt 一致"）。
  // 红过的方式：把 ProbeStunChain 之后那行 EmitPathLog 删掉 -> 本段红。
  bool stun_line_logged = false;
  for (const std::string& line : logs) {
    if (line.rfind("stun=", 0) == 0 && line == attempt.stun_line) {
      stun_line_logged = true;
    }
  }
  CHECK(stun_line_logged);
  CHECK(!attempt.stun_line.empty());
}

// 打洞成功之后，输入往返必须落进「注入 RTT×1.2 + 50」。
//
// 红过的方式：把 kPunchedBudgetMs 设成 100（比 600ms 的真实往返小）→ 本用例红；
// 或把 VirtualNet 的 base delay 去掉（SetBaseDelayMs(300) 删掉）→ 实测掉到 0ms，
// 第二条断言（下界）红 —— 说明这条用例真的在量链路成本，而不是在量"函数被调用了"。
TEST(p2p_wiring_punched_input_rtt_under_injected_delay) {
  FakeClock clock;
  VirtualNet net(clock);
  net.SetBaseDelayMs(kOneWayMs);
  net.SetLoss(0.01, 20261205);
  net.EnableStunResponder(true);
  SimNat* nat_a = net.AddNat(NatKind::kCone);
  SimNat* nat_b = net.AddNat(NatKind::kCone);
  const UdpAddress stun = net.AddPublicEndpoint("198.51.100.1", 3478);
  net.AddPublicEndpoint("198.51.100.1", 3479);

  auto rv = std::make_shared<Rendezvous>();
  auto punch_state = std::make_shared<DeferredPunch>();
  SideWire wire_host{&net, nat_a, "rtt-host", rv, punch_state, 3000};
  SideWire wire_client{&net, nat_b, "rtt-client", rv, punch_state, 3000};
  PunchWiringConfig host_config = MakeConfig(wire_host, stun);
  PunchWiringConfig client_config = MakeConfig(wire_client, stun);
  // RTO 与"实际往返"必须匹配：缺省 200ms 是按跨城 RTT 60~120ms 定的，把 600ms 的往返
  // 当丢包会让窗口一路退到 1 片（这条在报告里作为产品缺陷单列，见 p2p_wiring.rto 一节）。
  host_config.stream.rto_ms = 900;
  client_config.stream.rto_ms = 900;
  RendezvousExchange host_exchange(rv, 0);
  RendezvousExchange client_exchange(rv, 1);

  std::vector<std::string> logs;
  const auto sink = [&logs](std::string_view line) { logs.emplace_back(line); };
  PunchAttempt host_attempt;
  std::thread host_thread([&] {
    host_attempt = RunPunchExchange(PunchRole::kHost, host_exchange, host_config, clock, sink);
  });
  PunchAttempt client_attempt =
      RunPunchExchange(PunchRole::kClient, client_exchange, client_config, clock, sink);
  host_thread.join();

  std::printf("    [punched] host=%s client=%s mapping=%s stats=%u/%u/%u\n",
              host_attempt.reason.c_str(), client_attempt.reason.c_str(),
              host_attempt.mapping.detail.c_str(), client_attempt.stats.probes_sent,
              client_attempt.stats.probes_received, client_attempt.stats.acks_received);
  CHECK(client_attempt.outcome == PunchOutcome::kPunched);
  CHECK(host_attempt.outcome == PunchOutcome::kPunched);
  CHECK(client_attempt.stream != nullptr);
  CHECK(host_attempt.stream != nullptr);
  // STUN 走的是真应答：mapping 必须是锥型（同一内网端口到两个目标映射出同一个公网端口）。
  CHECK(host_attempt.mapping.ok);
  CHECK(host_attempt.mapping.mapping == NatMapping::EndpointIndependent);

  client_attempt.stream->SetTimeout(0, 0);
  host_attempt.stream->SetTimeout(0, 0);
  bool warm_ok = false;
  const std::uint32_t warm = StreamRoundTripMs(*client_attempt.stream, *host_attempt.stream, clock, 0,
                                               nullptr, &warm_ok);
  std::printf("    [punched] warmup_rtt_ms=%u warmup_ok=%d%c", warm, warm_ok ? 1 : 0,
              static_cast<char>(10));
  { const auto cs = client_attempt.stream->stats(); const auto hs = host_attempt.stream->stats(); std::printf("    [diag] c_tx=%llu c_rx=%llu c_wait=%u h_tx=%llu h_rx=%llu h_wait=%u h_peer=%s%c", (unsigned long long)cs.segments_sent, (unsigned long long)cs.segments_received, cs.rx_waiting_for, (unsigned long long)hs.segments_sent, (unsigned long long)hs.segments_received, hs.rx_waiting_for, nycdesk::transport::UdpAddressText(host_attempt.stream->peer()).c_str(), (char)10); }
  const std::uint32_t first =
      StreamRoundTripMs(*client_attempt.stream, *host_attempt.stream, clock, 1, nullptr);
  const std::uint32_t second =
      StreamRoundTripMs(*client_attempt.stream, *host_attempt.stream, clock, 2, nullptr);
  const std::uint32_t third =
      StreamRoundTripMs(*client_attempt.stream, *host_attempt.stream, clock, 3, nullptr);
  const auto st = client_attempt.stream->stats();
  std::printf("    [punched] input_rtt_ms=%u,%u,%u budget=%u segs=%llu retx=%llu rto_fires=%llu\n",
              first, second, third, kPunchedBudgetMs,
              static_cast<unsigned long long>(st.segments_sent),
              static_cast<unsigned long long>(st.segments_retransmitted),
              static_cast<unsigned long long>(st.rto_fires));
  CHECK(first <= kPunchedBudgetMs);
  CHECK(second <= kPunchedBudgetMs);
  CHECK(third <= kPunchedBudgetMs);
  // 下界：往返必须真的包含两倍单向延迟（否则量到的不是这条链路）。
  CHECK(second >= 2 * kOneWayMs);
  // 裁决 1（NYCD-158）：可靠流的初值 RTO 必须由打洞量到的 RTT 推，而不是写死 200ms。
  // 这两条一起钉：rtt 是真的往返，而且**推导结果真的落到了这条流上**（不是死代码）。
  std::printf("    [punched] punch_rtt_ms=%u stream_rto_ms=%u retx=%llu rto_fires=%llu%c",
              client_attempt.stats.rtt_ms, st.rto_current_ms,
              static_cast<unsigned long long>(st.segments_retransmitted),
              static_cast<unsigned long long>(st.rto_fires), static_cast<char>(10));
  CHECK(client_attempt.stats.rtt_ms >= 2 * kOneWayMs);
  CHECK(client_attempt.stats.rtt_ms <= 2 * kOneWayMs * 3 / 2);
  CHECK_EQ(st.rto_current_ms, nycdesk::transport::DeriveInitialRtoMs(client_attempt.stats.rtt_ms));
  // 1% 丢包下三轮往返的重传次数必须有界（RTO 小于 RTT 时这个数会飙起来）。
  CHECK(st.segments_retransmitted <= 3);
}

namespace {

// 一台"中继"：两个公网端点，收到的字节原样从另一个端点转发出去。
// 它存在的理由是把"中继比直连多一跳"这件事变成可测的数字 —— 用户现场的 894ms 正是
// 手机→中继→家宽两跳的和，而不是任何一处代码的延迟。
struct RelayForwarder {
  nycdesk::transport::UdpSocket* in{nullptr};
  nycdesk::transport::UdpSocket* out{nullptr};
  UdpAddress client_address;
  UdpAddress host_address;

  void Pump() {
    std::uint8_t buffer[1600];
    for (int round = 0; round < 64; ++round) {
      std::size_t got = 0;
      UdpAddress from;
      if (in != nullptr && in->RecvFrom(buffer, sizeof(buffer), &got, &from, 0) == Status::Ok &&
          got > 0) {
        client_address = from;
        (void)out->SendTo(host_address, nycdesk::MakeSpan(buffer, got));
        continue;
      }
      if (out != nullptr && out->RecvFrom(buffer, sizeof(buffer), &got, &from, 0) == Status::Ok &&
          got > 0) {
        host_address = from;
        (void)in->SendTo(client_address, nycdesk::MakeSpan(buffer, got));
        continue;
      }
      break;
    }
  }
};

}  // namespace

// 中继路径的 RTT ≈ 两段单向延迟之和：客户端→中继 300 + 中继→宿主 300，往返 4 跳。
//
// 红过的方式：把 RelayForwarder::Pump 里的转发去掉（两端各自闭嘴）→ 实测掉到 0ms，
// 「≥ 2×(2×300) − 50」这一条红。
TEST(p2p_wiring_relay_path_rtt_is_sum_of_hops) {
  FakeClock clock;
  VirtualNet net(clock);
  net.SetBaseDelayMs(kOneWayMs);
  SimNat* nat_client = net.AddNat(NatKind::kCone);
  SimNat* nat_host = net.AddNat(NatKind::kCone);
  auto relay_in_socket = net.AddHostSocket(nullptr, "relay-in");
  auto relay_out_socket = net.AddHostSocket(nullptr, "relay-out");
  auto client_socket = net.AddHostSocket(nat_client, "relay-client");
  auto host_socket = net.AddHostSocket(nat_host, "relay-host");

  RelayForwarder relay;
  relay.in = relay_in_socket.get();
  relay.out = relay_out_socket.get();
  const UdpAddress relay_in_address = net.AddressOf(relay_in_socket.get());
  const UdpAddress relay_out_address = net.AddressOf(relay_out_socket.get());
  // 两端的公网映射：客户端先往中继问一次（真实路径上就是"连上中继"那一步），
  // 宿主的映射由它自己的首次发送建立。
  relay.client_address =
      nat_client->TranslateOutbound(net.AddressOf(client_socket.get()), relay_in_address);
  relay.host_address =
      nat_host->TranslateOutbound(net.AddressOf(host_socket.get()), relay_out_address);

  nycdesk::transport::UdpStreamConfig stream_config;
  stream_config.rto_ms = 900;  // 见报告：200ms 缺省值是给跨城 RTT 定的，600ms 链路上会误判丢包
  auto client_stream = nycdesk::transport::MakeUdpStreamSocket(
      std::move(client_socket), relay_in_address, 0x9A9A9AULL, stream_config, clock);
  auto host_stream = nycdesk::transport::MakeUdpStreamSocket(
      std::move(host_socket), relay_out_address, 0x9A9A9AULL, stream_config, clock);


  // 两端的读都必须非阻塞：中继的转发是在**本线程**的 pump 里做的，一条阻塞读会把
  // 假时钟推走 5 秒而转发一寸都没动 —— 量到的就是"超时"而不是链路（这一条踩过一次）。
  client_stream->SetTimeout(0, 0);
  host_stream->SetTimeout(0, 0);
  const auto pump = [&relay] { relay.Pump(); };
  // 与打洞那条同一条理由：首包反向那一次不计入稳态判据（OPEN 项见报告）。
  bool warm_ok = false;
  const std::uint32_t warm =
      StreamRoundTripMs(*client_stream, *host_stream, clock, 0, pump, &warm_ok);
  std::printf("    [relay] warmup_rtt_ms=%u warmup_ok=%d%c", warm, warm_ok ? 1 : 0,
              static_cast<char>(10));
  const std::uint32_t rtt = StreamRoundTripMs(*client_stream, *host_stream, clock, 2, pump);
  const std::uint32_t rtt2 = StreamRoundTripMs(*client_stream, *host_stream, clock, 3, pump);
  std::printf("    [relay] delivered=%llu dropped=%llu client=%s host=%s\n",
              static_cast<unsigned long long>(net.delivered()),
              static_cast<unsigned long long>(net.dropped()),
              nycdesk::transport::UdpAddressText(relay.client_address).c_str(),
              nycdesk::transport::UdpAddressText(relay.host_address).c_str());
  const std::uint32_t relay_floor = 2 * (2 * kOneWayMs) - 50;
  std::printf("    [relay] input_rtt_ms=%u,%u floor=%u\n", rtt, rtt2, relay_floor);
  CHECK(rtt >= relay_floor);
  CHECK(rtt <= 2 * (2 * kOneWayMs) + 200);
  CHECK(rtt2 >= relay_floor);
  CHECK(rtt2 <= 2 * (2 * kOneWayMs) + 200);
}

// 线上格式的**跨语言**金标（NYCD-158）：native 的编码器与 Kotlin 的 `P2pWire`/`Stun`
// 对着同一份 `tests/fixtures/p2p_wire_vectors.json` 断言。任何一侧改了字节序或偏移，
// 都会在那一侧先红 —— 而不是等到真机上"两边各写一个自洽的假实现"互相点头。
//
// 红过的方式：把 EncodeUdpStreamHeader 里的 ack_bits 写到 +12（与 ack 重叠）→ 第一条断言红。
TEST(p2p_wiring_wire_vectors_match_fixture) {
  std::FILE* file = std::fopen(NYCDESK_P2P_VECTOR_FIXTURE, "rb");
  CHECK(file != nullptr);
  std::string text;
  if (file != nullptr) {
    char buffer[4096];
    std::size_t got = 0;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
      text.append(buffer, got);
    }
    std::fclose(file);
  }
  CHECK(!text.empty());

  // 十六进制用 common/hex.hpp 那一份（同一个转换写两遍是 dup 门禁里最容易被漏掉的一类重复）。
  const auto hex = [](const std::uint8_t* data, std::size_t size) {
    return nycdesk::HexLower(nycdesk::MakeSpan(data, size));
  };

  // 3 档流头：全 1、高位 ack_bits、真实票据。
  struct StreamCase {
    std::uint64_t ticket;
    std::uint32_t seq;
    std::uint32_t ack;
    std::uint32_t bits;
    const char* expected;
  };
  const StreamCase streams[] = {
      {0x5151515151515151ULL, 0, 0, 0, "5151515151515151000000000000000000000000"},
      {0x0102030405060708ULL, 1, 2, 0x80000001u, "0102030405060708000000010000000280000001"},
      {0xFFFFFFFFFFFFFFFFULL, 0xFFFFFFFFu, 0x80000000u, 0x01020304u,
       "ffffffffffffffffffffffff8000000001020304"},
  };
  for (const StreamCase& item : streams) {
    std::uint8_t header[nycdesk::transport::kUdpStreamHeaderBytes] = {0};
    nycdesk::transport::EncodeUdpStreamHeader(item.ticket, item.seq, item.ack, item.bits, header);
    CHECK_EQ(hex(header, sizeof(header)), std::string(item.expected));
    CHECK(text.find(item.expected) != std::string::npos);  // 同一个字节串必须在夹具里
  }

  // 3 档探测头：probe / ack / 大 token。
  struct PunchCase {
    std::uint8_t kind;
    std::uint16_t token;
    std::uint64_t ticket;
    const char* expected;
  };
  const PunchCase punches[] = {
      {nycdesk::transport::kPunchKindProbe, 1, 0x5151515151515151ULL,
       "4e594350010100015151515151515151"},
      {nycdesk::transport::kPunchKindAck, 1, 0x5151515151515151ULL, "4e594350010200015151515151515151"},
      {nycdesk::transport::kPunchKindProbe, 0x1234, 0x00000000000000FFULL,
       "4e5943500101123400000000000000ff"},
  };
  for (const PunchCase& item : punches) {
    std::uint8_t datagram[nycdesk::transport::kPunchDatagramBytes] = {0};
    nycdesk::transport::EncodePunchDatagram(item.kind, item.token, item.ticket, datagram);
    CHECK_EQ(hex(datagram, sizeof(datagram)), std::string(item.expected));
    CHECK(text.find(item.expected) != std::string::npos);
  }

  // STUN Binding Request（固定 txid → 固定 20 字节）。
  std::uint8_t transaction[nycdesk::transport::kStunTransactionIdBytes] = {0x01, 0x02, 0x03, 0x04,
                                                                         0x05, 0x06, 0x07, 0x08,
                                                                         0x09, 0x0a, 0x0b, 0x0c};
  std::vector<std::uint8_t> request;
  nycdesk::transport::BuildBindingRequest(transaction, &request);
  const std::string request_hex = hex(request.data(), request.size());
  std::printf("    [wire] stun_request=%s%c", request_hex.c_str(), static_cast<char>(10));
  CHECK_EQ(request_hex, std::string("000100002112a4420102030405060708090a0b0c"));
  CHECK(text.find(request_hex) != std::string::npos);
}

// ---- STUN 候选链（NYCD-158）：配置 → 信令主机 → 内置兜底，去重保序 ----
//
// 为什么要链：用户自建的信令机实测只有 8443/TCP 通、3478/UDP 不回包，单目标实现会让整条
// 打洞先白等一轮 STUN 超时，日志里看起来却像"对端不可达"。
// 红过的方式：把 BuildStunCandidates 里的去重循环去掉 → 第一条断言红（重复项吃掉名额）；
// 去掉 kFallbackStunHost 的 append_host → 第二条红。
TEST(p2p_wiring_stun_candidates_order_and_dedupe) {
  const UdpAddress configured = PbxAddress("203.0.113.9", 3478);
  const std::vector<UdpAddress> chain = BuildStunCandidates({configured, configured}, "119.166.153.113");
  CHECK_EQ(chain.size(), static_cast<std::size_t>(3));
  CHECK_EQ(std::string(chain[0].host), std::string("203.0.113.9"));
  CHECK_EQ(std::string(chain[1].host), std::string("119.166.153.113"));
  CHECK_EQ(chain[1].port, static_cast<std::uint16_t>(3478));
  CHECK_EQ(std::string(chain[2].host), std::string("100.27.204.28"));

  // 用户现场这条：显式配置就等于信令主机时，链里不许出现两遍同一个地址。
  const UdpAddress signaling_stun = PbxAddress("119.166.153.113", 3478);
  const std::vector<UdpAddress> live = BuildStunCandidates({signaling_stun}, "119.166.153.113");
  CHECK_EQ(live.size(), static_cast<std::size_t>(2));
  CHECK_EQ(std::string(live[1].host), std::string("100.27.204.28"));

  const std::vector<UdpAddress> fallback_only = BuildStunCandidates({}, "100.27.204.28");
  CHECK_EQ(fallback_only.size(), static_cast<std::size_t>(1));
  CHECK_EQ(std::string(fallback_only[0].host), std::string("100.27.204.28"));

  // 上限 3：每项一次探测预算，再多就把打洞那 3 秒吃掉。
  const std::vector<UdpAddress> many =
      BuildStunCandidates({PbxAddress("203.0.113.1", 3478), PbxAddress("203.0.113.2", 3478),
                           PbxAddress("203.0.113.3", 3478), PbxAddress("203.0.113.4", 3478)},
                          "");
  CHECK_EQ(many.size(), static_cast<std::size_t>(3));
}

// 只回一个目标的 STUN 替身：live 上的 Binding Request 立刻回，其它一律超时（推进假时钟）。
//
// 为什么不用 VirtualNet 的 STUN 应答器：它对**任何**公网目的地址都会回包，所以"这一项不通、
// 下一项通"这个时序根本造不出来 —— 第一版链用例就是这么假绿的（死地址活得好好的）。
class OneTargetStunSocket final : public nycdesk::transport::UdpSocket {
 public:
  OneTargetStunSocket(FakeClock* clock, const UdpAddress& live) : clock_(clock), live_(live) {}

  Status SendTo(const UdpAddress& to, ByteSpan payload) override {
    if (!to.valid() || payload.size < 20) {
      return Status::InvalidArgument;
    }
    if (std::strcmp(to.host, live_.host) != 0 || to.port != live_.port) {
      return Status::Ok;
    }
    std::uint8_t reply[40] = {0};
    std::size_t wrote = 0;
    const UdpAddress mapped = nycdesk::test::detail::MakeAddress("203.0.113.77", 50000);
    if (nycdesk::test::detail::BuildStunBindingSuccess(to, payload.data, payload.size, mapped, reply,
                                                      sizeof(reply), &wrote)) {
      pending_.assign(reply, reply + wrote);
      from_ = to;
    }
    return Status::Ok;
  }

  Status RecvFrom(void* out, std::size_t cap, std::size_t* got, UdpAddress* from,
                  std::uint32_t timeout_ms) override {
    *got = 0;
    if (!pending_.empty()) {
      const std::size_t size = pending_.size() < cap ? pending_.size() : cap;
      std::memcpy(out, pending_.data(), size);
      *got = size;
      if (from != nullptr) {
        *from = from_;
      }
      pending_.clear();
      return Status::Ok;
    }
    clock_->AdvanceMs(timeout_ms == 0 ? 1 : timeout_ms);
    return Status::Timeout;
  }

  std::uint16_t bound_port() const override { return 50000; }
  void Close() override {}

 private:
  FakeClock* clock_;
  UdpAddress live_;
  UdpAddress from_{};
  std::vector<std::uint8_t> pending_;
};

// 换目标必须留痕：行里写清用的是哪个、前一个为什么被跳过。
// 红过的方式：把 ProbeStunChain 成功分支里的 `(fallback#...)` 段删掉 → 第二条断言红；
// 把换目标前的探测删掉（直接跳到最后一项）→ 第一条（used_index/时间下界）红。
TEST(p2p_wiring_stun_chain_falls_back_and_says_why) {
  FakeClock clock;
  const UdpAddress live = PbxAddress("198.51.100.1", 3478);
  const UdpAddress dead = PbxAddress("203.0.113.7", 3478);
  OneTargetStunSocket socket(&clock, live);
  const StunChainResult chain = ProbeStunChain(socket, {dead, live}, 500, clock);
  std::printf("    [chain] %s\n", chain.line.c_str());
  CHECK(chain.mapping.ok);
  CHECK_EQ(chain.used_index, static_cast<std::size_t>(2));
  CHECK_EQ(chain.line, std::string("stun=") + Text(live) + "(fallback#2 from=" + Text(dead) +
                           " reason=unreachable)");
  // 第一项真的等满一轮才换（不是被跳过）：少了这一条，"立刻换下一个"也能让上面全绿。
  CHECK(clock.NowUs() / 1000u >= 500);
}

// 全失败：行里必须带**最后一项**的原始 detail —— "都不通"对用户没用，最后那句才指向去改什么。
// 红过的方式：把 ProbeStunChain 全失败分支里的 detail 段删掉 → 第一条红；
// 把 `chain.mapping` 留在第一项（不覆盖成最后一项）→ 第二条红。
TEST(p2p_wiring_stun_chain_all_unreachable_keeps_last_detail) {
  FakeClock clock;
  const UdpAddress first = PbxAddress("203.0.113.7", 3478);
  const UdpAddress last = PbxAddress("203.0.113.8", 3478);
  OneTargetStunSocket socket(&clock, PbxAddress("198.51.100.1", 3478));
  const StunChainResult chain = ProbeStunChain(socket, {first, last}, 500, clock);
  std::printf("    [chain-dead] %s\n", chain.line.c_str());
  CHECK(!chain.mapping.ok);
  CHECK_EQ(chain.used_index, static_cast<std::size_t>(0));
  CHECK(chain.line.find("stun=none tried=" + Text(first) + "," + Text(last)) == 0);
  CHECK(chain.line.find("detail=") != std::string::npos);
  // detail 必须是**最后一项**的原因，而不是第一项的。
  CHECK(chain.line.find("STUN 无回包（" + Text(last) + "）") != std::string::npos);
  CHECK(chain.line.find("未开端口") != std::string::npos);
}
