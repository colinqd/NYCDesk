// 多候选竞速（NYCD-146）单测。
//
// 这一层要钉住的是四件**产品事实**，不是实现细节：
//   1. 同网段优先：局域网候选先发起，公网/中继候选错开 300ms，先连上的赢；
//   2. 跨网络可用：只有公网候选时也能连上（局域网那条黑洞不拖累它）；
//   3. 都连不上时有明确上限（300 + 2000 = 2.3 秒 ≤ 2.5 秒），不许吃满 6 秒；
//   4. 失败文案必须给「为什么 + 该做什么」，并且**身份类失败不许被洗成超时**。
//
// 时钟是真的（steady_clock）：竞速的判据本来就是"多久"，用假时钟会把等待也假掉。
// 为了让这一层不依赖外网，拨号器是脚本化的；真 socket 只在最后一条用 loopback 验一次
// （回环监听端充当"路由器外部端口"）。

#include <chrono>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "fake_socket.hpp"
#include "mini_test.hpp"
#include "nycdesk/net/candidate_race.hpp"
#include "nycdesk/transport/net.hpp"

namespace {

using nycdesk::Status;
using nycdesk::net::AssessCandidate;
using nycdesk::net::CandidateDialer;
using nycdesk::net::CandidateFamily;
using nycdesk::net::InSameSubnet;
using nycdesk::net::IsPrivateOrNat;
using nycdesk::net::LocalV4;
using nycdesk::net::RaceCandidates;
using nycdesk::net::RaceOptions;
using nycdesk::net::RaceResult;
using nycdesk::protocol::Candidate;

Candidate MakeCandidate(const std::string& addr, std::uint16_t port, std::uint32_t priority,
                        const std::string& kind) {
  Candidate candidate;
  candidate.addr = addr;
  candidate.port = port;
  candidate.priority = priority;
  candidate.kind = kind;
  candidate.proto = "tcp";
  return candidate;
}

// 脚本化拨号器：按地址给出"连上 / 黑洞 / 硬失败"，并记录每条候选**第一次**开始拨的
// 相对时刻（用来断言 300ms 错开，而不是只断言谁赢）。
class ScriptedDialer final : public CandidateDialer {
 public:
  struct Behavior {
    bool connect{false};
    std::uint32_t connect_delay_ms{0};
    Status failure{Status::Timeout};
  };

  void Set(const std::string& addr, Behavior behavior) {
    std::lock_guard<std::mutex> lock(mu_);
    behaviors_[addr] = behavior;
  }

  Status Dial(const Candidate& candidate, std::uint32_t budget_ms,
              std::unique_ptr<nycdesk::transport::Socket>* out) override {
    RecordStart(candidate.addr);
    Behavior behavior;
    {
      std::lock_guard<std::mutex> lock(mu_);
      behavior = behaviors_[candidate.addr];
      ++calls_;
    }
    // 黑洞：睡满这一片的预算再返回 Timeout（真实拨号就是这个节奏）。
    if (!behavior.connect && behavior.failure == Status::Timeout) {
      std::this_thread::sleep_for(std::chrono::milliseconds(budget_ms));
      return Status::Timeout;
    }
    if (behavior.connect) {
      const std::uint32_t wait = behavior.connect_delay_ms < budget_ms ? behavior.connect_delay_ms
                                                                       : budget_ms;
      std::this_thread::sleep_for(std::chrono::milliseconds(wait));
      if (wait >= budget_ms) {
        return Status::Timeout;
      }
      out->reset(new nycdesk::test::FakeSocket(&link_, true));
      return Status::Ok;
    }
    return behavior.failure;
  }

  std::uint64_t StartOffsetMs(const std::string& addr) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = starts_.find(addr);
    return it == starts_.end() ? UINT64_MAX : it->second;
  }

  int calls() {
    std::lock_guard<std::mutex> lock(mu_);
    return calls_;
  }

 private:
  void RecordStart(const std::string& addr) {
    std::lock_guard<std::mutex> lock(mu_);
    if (starts_.count(addr) != 0) {
      return;
    }
    starts_[addr] = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start_)
            .count());
  }

  std::mutex mu_;
  std::map<std::string, Behavior> behaviors_;
  std::map<std::string, std::uint64_t> starts_;
  int calls_{0};
  nycdesk::test::FakeLink link_;
  const std::chrono::steady_clock::time_point start_{std::chrono::steady_clock::now()};
};

std::vector<LocalV4> LocalHome() { return {LocalV4{"192.168.110.55", 24}, LocalV4{"127.0.0.1", 8}}; }

// 最典型的候选表：一条家里的局域网 + 一条端口映射出来的公网。多数用例只用这两条。
std::vector<Candidate> LanAndWan() {
  return {MakeCandidate("192.168.110.228", 7812, 100, "host"),
          MakeCandidate("203.0.113.7", 7812, 50, "wan")};
}

}  // namespace

// ---------------------------------------------------------------------------
// 归类：同一套判据（NYCD-144 的语义在 C++ 侧）
// ---------------------------------------------------------------------------

TEST(candidate_race_classify_private_same_subnet_is_lan) {
  const Candidate candidate = MakeCandidate("192.168.110.228", 7812, 100, "host");
  const auto assessment = AssessCandidate(candidate, LocalHome());
  CHECK(assessment.family == CandidateFamily::kLan);
}

TEST(candidate_race_classify_private_other_subnet_is_unusable) {
  const Candidate candidate = MakeCandidate("192.168.110.228", 7812, 100, "host");
  const auto assessment = AssessCandidate(candidate, {LocalV4{"10.69.150.157", 24}});
  CHECK(assessment.family == CandidateFamily::kUnusable);
  // 理由必须包含"不在它的网段内"这类可读说明，不能只留一个地址。
  CHECK(assessment.reason.find("网段") != std::string::npos);
}

TEST(candidate_race_classify_prefix_is_respected) {
  // /16 的局域网：同一个 10.1.x 网段内是 lan，10.2.x 不是。
  const std::vector<LocalV4> local{LocalV4{"10.1.5.7", 16}};
  CHECK(InSameSubnet("10.1.200.3", local));
  CHECK(!InSameSubnet("10.2.0.3", local));
  CHECK(IsPrivateOrNat("100.64.3.9"));
  CHECK(!IsPrivateOrNat("203.0.113.7"));
}

TEST(candidate_race_classify_public_is_wan) {
  const auto assessment = AssessCandidate(MakeCandidate("203.0.113.7", 7812, 50, "wan"), LocalHome());
  CHECK(assessment.family == CandidateFamily::kWan);
}

TEST(candidate_race_classify_relay_kind_is_its_own_family) {
  // 中继候选不参与地址归类：它的可达性由服务器保证，判据只有"拨得通吗"。
  const auto assessment =
      AssessCandidate(MakeCandidate("198.51.100.9", 9000, 10, "relay"), LocalHome());
  CHECK(assessment.family == CandidateFamily::kRelay);
}

TEST(candidate_race_classify_loopback_and_wildcard_are_unusable) {
  // 本机没有回环网卡时，127.0.0.1 候选就是"连回自己"。
  const auto loopback = AssessCandidate(MakeCandidate("127.0.0.1", 7812, 100, "host"),
                                        {LocalV4{"10.0.0.5", 24}});
  CHECK(loopback.family == CandidateFamily::kUnusable);
  // 本机带回环时允许（--advertise 127.0.0.1 的本机自测形态）。
  const auto allowed = AssessCandidate(MakeCandidate("127.0.0.1", 7812, 100, "host"), LocalHome());
  CHECK(allowed.family == CandidateFamily::kWan);
  const auto wildcard = AssessCandidate(MakeCandidate("0.0.0.0", 7812, 100, "host"), LocalHome());
  CHECK(wildcard.family == CandidateFamily::kUnusable);
}

// ---------------------------------------------------------------------------
// 竞速
// ---------------------------------------------------------------------------

TEST(candidate_race_lan_wins_when_both_reachable) {
  ScriptedDialer dialer;
  dialer.Set("192.168.110.228", {true, 40, Status::Timeout});
  dialer.Set("203.0.113.7", {true, 10, Status::Timeout});
  const std::vector<Candidate> candidates = LanAndWan();
  const RaceResult result = RaceCandidates(candidates, LocalHome(), RaceOptions{}, &dialer);
  CHECK(result.connected());
  CHECK(result.winner.addr == "192.168.110.228");
  // 局域网那条在 t=0 就发起，赢家必须是它；公网那条就算更快也不许抢在前面。
  CHECK(result.elapsed_ms < 300);
}

TEST(candidate_race_wan_starts_after_stagger_and_wins_when_lan_blackholes) {
  ScriptedDialer dialer;
  dialer.Set("192.168.110.228", {false, 0, Status::Timeout});  // 黑洞：1 秒预算
  dialer.Set("203.0.113.7", {true, 5, Status::Timeout});
  const std::vector<Candidate> candidates = LanAndWan();
  const RaceResult result = RaceCandidates(candidates, LocalHome(), RaceOptions{}, &dialer);
  CHECK(result.connected());
  CHECK(result.winner.addr == "203.0.113.7");
  // 公网候选必须**错开**发起（不等局域网那条彻底失败，也不跟它同拍）。
  const std::uint64_t wan_start = dialer.StartOffsetMs("203.0.113.7");
  CHECK(wan_start >= 250);
  CHECK(wan_start <= 600);
  CHECK(result.elapsed_ms < 1500);
  // 明显快于"串行等局域网超时"（那会是 1 秒起步）。
  CHECK(result.elapsed_ms < 1000);
}

TEST(candidate_race_all_blackhole_finishes_within_budget) {
  ScriptedDialer dialer;
  dialer.Set("192.168.110.228", {false, 0, Status::Timeout});
  dialer.Set("203.0.113.7", {false, 0, Status::Timeout});
  const std::vector<Candidate> candidates = LanAndWan();
  const RaceResult result = RaceCandidates(candidates, LocalHome(), RaceOptions{}, &dialer);
  CHECK(!result.connected());
  CHECK(result.status == Status::Timeout);
  // 上限：300ms 错开 + 2 秒公网预算 = 2.3 秒；留 200ms 调度余量。
  CHECK(result.elapsed_ms <= 2500);
  CHECK(result.elapsed_ms >= 2000);
  // 文案：为什么 + 该做什么（三个出路）。
  CHECK(result.message.find("为什么") != std::string::npos);
  CHECK(result.message.find("该做什么") != std::string::npos);
  CHECK(result.message.find("中继") != std::string::npos);
  // 每条候选的结局都要留痕（验收/日志要能说清"哪条、为什么"）。
  CHECK(result.trace.size() == 2);
}

TEST(candidate_race_private_other_subnet_is_not_dialed_at_all) {
  ScriptedDialer dialer;
  dialer.Set("192.168.110.228", {true, 1, Status::Timeout});
  const std::vector<Candidate> candidates{MakeCandidate("192.168.110.228", 7812, 100, "host")};
  const std::vector<LocalV4> local{LocalV4{"10.69.150.157", 24}};
  const RaceResult result = RaceCandidates(candidates, local, RaceOptions{}, &dialer);
  CHECK(!result.connected());
  // 关键：**一次都没拨**。拨出去只会换来一次 6 秒超时（NYCD-144 的现场）。
  CHECK_EQ(dialer.calls(), 0);
  CHECK(result.elapsed_ms < 100);
  CHECK(result.message.find("同一") != std::string::npos);
  CHECK(result.message.find("中继") != std::string::npos);
}

TEST(candidate_race_identity_error_aborts_instead_of_falling_through) {
  ScriptedDialer dialer;
  dialer.Set("192.168.110.228", {false, 0, Status::PinMismatch});
  dialer.Set("203.0.113.7", {true, 1, Status::Timeout});
  const std::vector<Candidate> candidates = LanAndWan();
  const RaceResult result = RaceCandidates(candidates, LocalHome(), RaceOptions{}, &dialer);
  // pin 不符是身份错误，不许"换一条候选试试"把它洗成超时或连上。
  CHECK(!result.connected());
  CHECK(result.status == Status::PinMismatch);
  CHECK(dialer.StartOffsetMs("203.0.113.7") == UINT64_MAX);
}

TEST(candidate_race_refused_candidate_does_not_block_the_winner) {
  ScriptedDialer dialer;
  // 被拒（IoError）是"这条死了"，不是身份错误：其余候选照跑。
  dialer.Set("192.168.110.228", {false, 0, Status::IoError});
  dialer.Set("203.0.113.7", {true, 20, Status::Timeout});
  const std::vector<Candidate> candidates = LanAndWan();
  const RaceResult result = RaceCandidates(candidates, LocalHome(), RaceOptions{}, &dialer);
  CHECK(result.connected());
  CHECK(result.winner.addr == "203.0.113.7");
}

// ---------------------------------------------------------------------------
// 真 socket：回环监听端充当"路由器外部端口"
// ---------------------------------------------------------------------------

namespace {

// 起一个只 accept 一次的监听端，并回一个字；返回绑定的端口。
class LoopbackPeer {
 public:
  bool Start() {
    nycdesk::transport::Listener* listener = nullptr;
    if (!nycdesk::IsOk(nycdesk::transport::OpenListener("127.0.0.1", 0, &listener)) ||
        listener == nullptr) {
      return false;
    }
    port_ = listener->bound_port();
    thread_ = std::thread([this, listener] {
      nycdesk::transport::Socket* accepted = nullptr;
      if (nycdesk::IsOk(listener->Accept(&accepted, 3000)) && accepted != nullptr) {
        std::uint8_t buffer[8]{};
        std::size_t got = 0;
        accepted->SetTimeout(2000, 2000);
        if (nycdesk::IsOk(accepted->Recv(buffer, sizeof(buffer), &got)) && got > 0) {
          const std::uint8_t reply[1] = {'p'};
          (void)accepted->Send(nycdesk::MakeSpan(reply, 1));
        }
        accepted->Close();
        delete accepted;
      }
      listener->Close();
      delete listener;
    });
    return true;
  }
  void Join() {
    if (thread_.joinable()) {
      thread_.join();
    }
  }
  std::uint16_t port() const { return port_; }

 private:
  std::uint16_t port_{0};
  std::thread thread_;
};

}  // namespace

TEST(candidate_race_real_loopback_wan_connects_and_carries_bytes) {
  LoopbackPeer peer;
  CHECK(peer.Start());
  if (peer.port() == 0) {
    return;
  }
  // 局域网候选指向一个**真实存在但没人听**的同网段端口：它会以 IoError 结束，
  // 不许拖住建链。公网候选是回环监听端（模拟路由器把外部端口转进来）。
  const std::vector<Candidate> candidates{
      MakeCandidate("192.168.110.228", 9, 100, "host"),
      MakeCandidate("127.0.0.1", peer.port(), 50, "wan")};
  const std::unique_ptr<CandidateDialer> dialer = nycdesk::net::CreateTransportDialer();
  RaceOptions options;
  options.wan_budget_ms = 2000;
  RaceResult result = RaceCandidates(candidates, LocalHome(), options, dialer.get());
  CHECK(result.connected());
  if (!result.connected()) {
    peer.Join();
    return;
  }
  CHECK(result.winner.addr == "127.0.0.1");
  CHECK(result.elapsed_ms < 2000);
  // 赢家拿到的是一条**真的能用**的连接：写一个字节，对端回一个字节。
  nycdesk::transport::Socket* socket = result.socket.get();
  socket->SetTimeout(2000, 2000);
  const std::uint8_t ping[1] = {'h'};
  CHECK(nycdesk::IsOk(socket->Send(nycdesk::MakeSpan(ping, 1))));
  std::uint8_t reply[8]{};
  std::size_t got = 0;
  CHECK(nycdesk::IsOk(socket->Recv(reply, sizeof(reply), &got)));
  CHECK_EQ(got, 1u);
  CHECK_EQ(reply[0], 'p');
  socket->Close();
  result.socket.reset();
  peer.Join();
}
