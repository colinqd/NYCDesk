// 「这次要不要先申请中继」的列表级判定（NYCD-145）+ 与竞速的分工（NYCD-146）。
//
// 钉住的是产品事实，不是实现细节：
//   1. 跨网络的私网候选（本机 10.69.x，候选 192.168.110.x）→ 一条都不拨，先申请中继；
//   2. 只要有一条值得拨（同网段 / 公网 / 端口映射）→ 交给竞速，不许提前判死；
//   3. 全不可达时**拨号器一次都不被调用**（这是"不发起任何直连拨号"的直接证据）；
//   4. 中继候选与空列表都不算直连目标。
//
// 判据本身（地址分族、前缀匹配）由 net/candidate_race.hpp 的 AssessCandidate 提供，
// 那两个方向的红证据钉在 candidate_race_test.cpp 里；这里钉的是"谁来下这个结论"。

#include <cstdint>
#include <string>
#include <vector>

#include "candidate_race_fixture.hpp"
#include "mini_test.hpp"
#include "nycdesk/net/candidate_race.hpp"
#include "nycdesk/session/candidate_reach.hpp"

namespace {

using Candidate = nycdesk::protocol::Candidate;
using nycdesk::net::LocalV4;
using nycdesk::net::RaceCandidates;
using nycdesk::net::RaceOptions;
using nycdesk::session::ChooseDirectAttempt;
using nycdesk::session::DialableCandidateCount;
using nycdesk::session::DirectChoice;
using nycdesk::test::MakeCandidate;
using nycdesk::test::ScriptedDialer;

// 移动网络上的本机：运营商大内网 10.69.x（现场就是这一段）。
std::vector<LocalV4> LocalCellular() { return {LocalV4{"10.69.150.157", 30}}; }
std::vector<LocalV4> LocalHome() { return {LocalV4{"192.168.110.55", 24}}; }

TEST(candidate_reach_home_candidate_from_cellular_prefers_relay) {
  const std::vector<Candidate> candidates = {MakeCandidate("192.168.110.228", 7812, 100, "host")};
  CHECK(DialableCandidateCount(candidates, LocalCellular()) == 0u);
  CHECK(ChooseDirectAttempt(candidates, LocalCellular()) == DirectChoice::kPreferRelay);
}

TEST(candidate_reach_same_subnet_still_attempts) {
  const std::vector<Candidate> candidates = {MakeCandidate("192.168.110.228", 7812, 100, "host")};
  CHECK(DialableCandidateCount(candidates, LocalHome()) == 1u);
  CHECK(ChooseDirectAttempt(candidates, LocalHome()) == DirectChoice::kAttempt);
}

TEST(candidate_reach_wan_candidate_always_attempted) {
  // 端口映射出来的公网候选（NYCD-146）与本地网段无关，从蜂窝网络看也必须试。
  const std::vector<Candidate> candidates = {MakeCandidate("203.0.113.7", 7812, 50, "wan")};
  CHECK(DialableCandidateCount(candidates, LocalCellular()) == 1u);
  CHECK(ChooseDirectAttempt(candidates, LocalCellular()) == DirectChoice::kAttempt);
}

TEST(candidate_reach_one_dialable_among_unusable_still_attempts) {
  // 一台机器同时公布家里的私网地址（跨网络到不了）和端口映射的公网地址：
  // 不能因为第一条不可达就把整批判死，否则能用的那条永远没人拨。
  const std::vector<Candidate> candidates = {MakeCandidate("192.168.110.228", 7812, 100, "host"),
                                              MakeCandidate("203.0.113.7", 7812, 50, "wan")};
  CHECK(DialableCandidateCount(candidates, LocalCellular()) == 1u);
  CHECK(ChooseDirectAttempt(candidates, LocalCellular()) == DirectChoice::kAttempt);
}

TEST(candidate_reach_relay_kind_is_not_a_direct_target) {
  // kind=relay 的候选是中继地址，不是直连目标：只有它时同样先申请中继。
  const std::vector<Candidate> candidates = {MakeCandidate("198.51.100.9", 3002, 10, "relay")};
  CHECK(DialableCandidateCount(candidates, LocalCellular()) == 0u);
  CHECK(ChooseDirectAttempt(candidates, LocalCellular()) == DirectChoice::kPreferRelay);
}

TEST(candidate_reach_empty_list_prefers_relay) {
  CHECK(DialableCandidateCount({}, LocalHome()) == 0u);
  CHECK(ChooseDirectAttempt({}, LocalHome()) == DirectChoice::kPreferRelay);
}

TEST(candidate_reach_unusable_list_dials_nothing) {
  // 直接证据：把这张"全不可达"的候选表交给竞速，拨号器一次都不被调用。
  // 也就是说即便调用方漏判，也不会真的去拨一条注定失败的地址。
  const std::vector<Candidate> candidates = {MakeCandidate("192.168.110.228", 7812, 100, "host"),
                                              MakeCandidate("192.168.111.7", 7812, 90, "host")};
  ScriptedDialer dialer;
  const nycdesk::net::RaceResult raced =
      RaceCandidates(candidates, LocalCellular(), RaceOptions{}, &dialer);
  CHECK(!raced.connected());
  CHECK(dialer.calls() == 0);
}

}  // namespace
