// 「这次要不要先申请中继、连直连都不要试」的纯判定（不碰 socket、不碰平台头）。
//
// 背景（NYCD-145）：蜂窝网络上的主控端拿到的候选是被控端的**局域网地址**（现场
// `192.168.110.228:7812`，本机在移动网络的 `10.69.x`）。按老路径客户端照着它拨满 6000ms，
// 然后报 `failed to connect … after 6000ms`——一个私网地址从另一个网络无论等多久都到不了，
// 而这段时间里它连中继票都没申请过，于是整次连接只能失败。
//
// 这里**不重新发明地址分类**：候选怎么归类（同网段 / 公网 / 中继 / 拨了也白拨）由
// `net/candidate_race.hpp` 的 `AssessCandidate` 回答——那是 NYCD-146 的端口映射与多候选
// 竞速已经在用的同一份判据（前缀感知、含 CGNAT 与链路本地）。本文件只回答**列表级**的
// 一个问题：这一批候选里还有没有值得拨的？
//   * 有 → 交给竞速（它内部本来就先试同网段、再错开公网候选）；
//   * 一个都没有 → 一次都不拨，先申请中继；中继不可用再由壳回落到直连（`relay_unavailable`）。
//
// 两层这么分的理由：可达性是**决定性**的（拨了白拨），竞速是**优化**（谁先连上）。
// 混在一起会让"全都不可达"表现为一次注定失败的竞速，日志里看不出真正的原因。

#ifndef NYCDESK_SESSION_CANDIDATE_REACH_HPP_
#define NYCDESK_SESSION_CANDIDATE_REACH_HPP_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/net/candidate_race.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

enum class DirectChoice : std::uint8_t {
  kAttempt = 0,      // 至少有一条候选值得拨：交给竞速
  kPreferRelay = 1,  // 一条都不值得拨：先申请中继，不发起任何直连拨号
};

// 这批候选里值得拨的有几条（纯函数，可单测）。`kLan` / `kWan` 算值得拨；
// `kRelay` 与 `kUnusable` 不算——中继候选不是直连目标，"拨了白拨"更不必试。
inline std::size_t DialableCandidateCount(const std::vector<protocol::Candidate>& candidates,
                                          const std::vector<net::LocalV4>& local) {
  std::size_t dialable = 0;
  for (const protocol::Candidate& candidate : candidates) {
    if (candidate.addr.empty() || candidate.port == 0) {
      continue;
    }
    const net::CandidateAssessment assessment = net::AssessCandidate(candidate, local);
    if (assessment.family == net::CandidateFamily::kLan ||
        assessment.family == net::CandidateFamily::kWan) {
      ++dialable;
    }
  }
  return dialable;
}

// 列表级判定：全都不值得拨时先申请中继。空列表也算"没有可拨的目标"——与
// `pairing_failed code=NO_CANDIDATE` 是两件事，调用方先处理空列表，再走到这里。
inline DirectChoice ChooseDirectAttempt(const std::vector<protocol::Candidate>& candidates,
                                        const std::vector<net::LocalV4>& local) {
  return DialableCandidateCount(candidates, local) == 0 ? DirectChoice::kPreferRelay
                                                        : DirectChoice::kAttempt;
}

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_CANDIDATE_REACH_HPP_
