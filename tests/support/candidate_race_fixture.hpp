// 多候选竞速的公共夹具（NYCD-146 引入，NYCD-145 的可达性判定复用同一份）。
//
// 搬到这里的原因只有一个：两个测试文件要拨同一批候选，第二个文件再抄一遍 ScriptedDialer
// 就是"测试夹具复制粘贴"，dup 门禁按 token 计会立刻抓到。夹具本身不改竞速语义。

#ifndef NYCDESK_TESTS_SUPPORT_CANDIDATE_RACE_FIXTURE_HPP_
#define NYCDESK_TESTS_SUPPORT_CANDIDATE_RACE_FIXTURE_HPP_

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "fake_socket.hpp"
#include "nycdesk/net/candidate_race.hpp"
#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace test {

using nycdesk::net::CandidateDialer;
using nycdesk::protocol::Candidate;
using nycdesk::Status;

inline Candidate MakeCandidate(const std::string& addr, std::uint16_t port, std::uint32_t priority,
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

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_SUPPORT_CANDIDATE_RACE_FIXTURE_HPP_
