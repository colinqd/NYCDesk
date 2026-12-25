// 多候选竞速（NYCD-146）：lookup 给出多条候选时，**并行**拨，先连上的赢。
//
// 为什么不再"挑一条 priority 最大的串行拨"：被控端在一个网络里，主控端可能在另一个网络。
// 串行时第一条不可达的候选会把整个建链预算吃掉（6 秒超时原文见 reports/NYCD-146.md），
// 而真正的出路（公网候选）排在它后面根本没机会被拨到。竞速把"选哪条"变成"哪条先回"，
// 同一份时间预算里所有候选都在跑。
//
// 判据（与 NYCD-144 的 CandidateRouting 同一套语义，C++ 侧重写）：
//   * 私有 / 链路本地 / 运营商级 NAT（100.64/10）的候选：只有本机在同网段才可能连上，
//     否则**根本不拨**（拨出去只会等一次超时）；
//   * 公网候选：拨，且与局域网那条**错开 300ms**发起 —— 同网段优先，但不串行等待；
//   * 单条预算：局域网 1 秒、公网 2 秒；两条都黑洞时总耗时 ≤ 2.3 秒（300ms 错开 + 2 秒）。
//
// 这一层是**纯策略 + 可注入拨号**（CandidateDialer），所以能在一个进程里用假拨号器
// 把"谁先赢""错开多少""都失败时的话怎么说"全部钉住，而不依赖真实网络。
// 真实拨号由调用方注入（主控端薄壳里是 DialSession），这里不认识 TLS、也不碰平台头。

#ifndef NYCDESK_NET_CANDIDATE_RACE_HPP_
#define NYCDESK_NET_CANDIDATE_RACE_HPP_

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace net {

// 本机一块网卡上的 IPv4 与前缀长度（`192.168.110.55` + 24）。
struct LocalV4 {
  std::string addr;
  unsigned prefix{32};
};

enum class CandidateFamily : std::uint8_t {
  // 本机与候选在同一网段：先拨，预算 1 秒。
  kLan = 0,
  // 公网地址（host 的端口映射 / srflx 反射地址 / 解析不了的主机名）：
  // 错开 300ms 拨，预算 2 秒。
  kWan = 1,
  // 中继候选（kind="relay"，NYCD-145 落地）：与 WAN 同时错开 300ms 发起 ——
  // 中继是兜底，但"先连上的赢"对兜底同样成立，所以它不排在直连后面串行等。
  kRelay = 2,
  // 拨了也白拨：回环（且本机没有回环）、通配、私有的异地地址、组播。
  kUnusable = 3,
};

struct CandidateAssessment {
  CandidateFamily family{CandidateFamily::kUnusable};
  std::string reason;  // 人话，直接进日志/失败文案
};

struct RaceOptions {
  std::uint32_t lan_budget_ms{1000};
  std::uint32_t wan_budget_ms{2000};
  // 公网候选相对局域网候选的发起延迟。同网段优先的代价只有这 300ms，
  // 而不是"等局域网那条彻底失败"。
  std::uint32_t stagger_ms{300};
  // 取消粒度：每条尝试每 slice 问一次"还要不要继续"。它同时是**入站预算**的粒度，
  // 所以局域网那条在连上之后最多再占用它一个 slice 就能被告停。
  std::uint32_t slice_ms{200};
  // 整轮硬上限（安全网）。正常路径 = 错开 300 + 单条 2000 = 2.3 秒；
  // 这条 4 秒是给"拨号器没按 budget 返回"的坏实现兜底的，不参与判据。
  std::uint32_t total_budget_ms{4000};
};

// 单条候选的归类（给竞速与日志共用）。
// kind 只影响**分族与预算**，不改变拨号方式：将来加一种候选（srflx 的反射地址、
// 新形态的中继）不需要改这里以外的任何一行 —— 输入是"候选列表 + 本机网络视图"。
CandidateAssessment AssessCandidate(const protocol::Candidate& candidate,
                                    const std::vector<LocalV4>& local);

// RFC1918 / 链路本地 / CGNAT（100.64.0.0/10）：公网上不可达，只能同网段直连。
bool IsPrivateOrNat(std::string_view addr);
// 候选地址是否落在本机某块网卡的网段里。非 IPv4 返回 false。
bool InSameSubnet(std::string_view candidate, const std::vector<LocalV4>& local);

// 拨一条候选（同步，最多 budget_ms）。Ok 时 *out 交出一条已建好的 socket。
//
// 为什么不让竞速自己开线程拨：真实拨号要 TLS pin 校验，而 pin 不符必须**最内层短路**
// （CREW 2026-11-26）。拨号器把非超时错误原样返回，竞速据此当场中止整轮 ——
// 不允许"这一条身份不对，换下一条试试"，那正是把安全错误洗成超时的老路。
class CandidateDialer {
 public:
  virtual ~CandidateDialer() = default;
  virtual Status Dial(const protocol::Candidate& candidate, std::uint32_t budget_ms,
                      std::unique_ptr<transport::Socket>* out) = 0;
};

// 产品用的拨号器：一条候选 = 一次 transport::Dial（TCP，不做 TLS）。
//
// 为什么在 common 而不是各个薄壳里各写一份：它是"拨号"唯一的产品实现，
// 主控端壳与单测用的必须是同一份，否则测过的那条路和真跑的那条路不是一条。
std::unique_ptr<CandidateDialer> CreateTransportDialer();

struct RaceResult {
  Status status{Status::NotFound};
  protocol::Candidate winner{};
  // 赢家那条连接（调用方接管）。为空 = 没连上。
  std::unique_ptr<transport::Socket> socket;
  std::uint64_t elapsed_ms{0};
  // 每一条候选的结局（`candidate=…:… family=… result=…`），按发生顺序。
  std::vector<std::string> trace;
  // 失败时给用户的话：**为什么 + 该做什么**。成功时为空。
  std::string message;

  // 测试辅助：仅 tests/native/candidate_race_test.cpp / candidate_reach_test.cpp 使用；
  // 生产路径直接判 socket 是否为空。
  bool connected() const { return socket != nullptr; }
};

// 并行拨所有可用候选，返回第一个连上的。
RaceResult RaceCandidates(const std::vector<protocol::Candidate>& candidates,
                          const std::vector<LocalV4>& local, const RaceOptions& options,
                          CandidateDialer* dialer);

// 没有可达候选时的那段话（失败文案的唯一来源，单测直接钉字符串里的关键承诺）。
std::string CandidateFailureMessage(const std::vector<protocol::Candidate>& candidates,
                                    const std::vector<LocalV4>& local);

}  // namespace net
}  // namespace nycdesk

#endif  // NYCDESK_NET_CANDIDATE_RACE_HPP_
