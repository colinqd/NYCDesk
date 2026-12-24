// 多候选竞速的实现（判据与并发模型见头文件）。
//
// 并发模型刻意做小：每条可用候选一个线程，线程里按 slice 轮询"还要不要继续"，
// 主线程在条件变量上等第一个结果。没有线程池、没有 future 链 —— 一次建链最多几条候选，
// 把调度写复杂只会让"谁先赢"变得难以在测试里断言。

#include "nycdesk/net/candidate_race.hpp"

#include "nycdesk/net/ipv4.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

namespace nycdesk {
namespace net {
namespace {

bool IsWildcardText(std::string_view text) {
  return text.empty() || text == "0.0.0.0" || text == "::" || text == "*";
}

bool IsIpv4Loopback(const unsigned char octets[4]) { return octets[0] == 127; }

// 组播/保留/广播：拨出去不会有单播对端。
bool IsNonUnicast(const unsigned char octets[4]) { return octets[0] >= 224; }

std::string JoinLocal(const std::vector<LocalV4>& local) {
  if (local.empty()) {
    return "本机没有可用的 IPv4 地址";
  }
  std::string text = "本机是 ";
  for (std::size_t index = 0; index < local.size(); ++index) {
    if (index != 0) {
      text += "、";
    }
    text += local[index].addr + "/" + std::to_string(local[index].prefix);
  }
  return text;
}

std::string EndpointText(const protocol::Candidate& candidate) {
  return candidate.addr + ":" + std::to_string(static_cast<unsigned>(candidate.port));
}

std::uint64_t ElapsedMs(std::chrono::steady_clock::time_point start) {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now() - start)
                                        .count());
}

struct Shared {
  std::mutex mu;
  std::condition_variable cv;
  std::atomic<bool> cancel{false};
  bool decided{false};
  bool aborted{false};
  Status abort_status{Status::Ok};
  int remaining{0};
  int winner_index{-1};
  std::unique_ptr<transport::Socket> winner_socket;
  std::vector<std::string> trace;
  std::vector<Status> statuses;
};

void RecordFinished(Shared& shared, int index, Status status, const std::string& note,
                    bool& notify) {
  std::lock_guard<std::mutex> lock(shared.mu);
  shared.statuses[static_cast<std::size_t>(index)] = status;
  shared.trace[static_cast<std::size_t>(index)] = note;
  --shared.remaining;
  notify = !shared.decided && shared.remaining == 0;
}

void DialLoop(Shared& shared, int index, const protocol::Candidate& candidate,
              std::uint32_t delay_ms, std::uint32_t budget_ms, const RaceOptions& options,
              CandidateDialer* dialer,
              std::chrono::steady_clock::time_point start) {
  // 两段预算都用 transport::Deadline 表达：它只算一次绝对时刻，重试不会把超时续上
  // （手写 now+duration 的循环在"每次醒来重算"里很容易写成"永远还剩一点"）。
  const long long elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
  const long long remaining_ms = static_cast<long long>(delay_ms) - elapsed_ms;
  if (remaining_ms > 0) {
    transport::Deadline start_deadline =
        transport::Deadline::AfterMillis(static_cast<std::uint32_t>(remaining_ms));
    while (!start_deadline.expired()) {
      if (shared.cancel.load()) {
        bool notify = false;
        RecordFinished(shared, index, Status::Timeout, "cancelled before start", notify);
        if (notify) {
          shared.cv.notify_all();
        }
        return;
      }
      // 等错开时间：按 slice 粒度唤醒，才能在赢家出现后立刻收手。
      const std::uint32_t nap = std::min(start_deadline.RemainingMs(), options.slice_ms);
      std::this_thread::sleep_for(std::chrono::milliseconds(nap));
    }
  }

  transport::Deadline deadline = transport::Deadline::AfterMillis(budget_ms);
  for (;;) {
    if (shared.cancel.load()) {
      bool notify = false;
      RecordFinished(shared, index, Status::Timeout, "cancelled", notify);
      if (notify) {
        shared.cv.notify_all();
      }
      return;
    }
    if (deadline.expired()) {
      bool notify = false;
      RecordFinished(shared, index, Status::Timeout, "timeout", notify);
      if (notify) {
        shared.cv.notify_all();
      }
      return;
    }
    const std::uint32_t slice = std::min(deadline.RemainingMs(), options.slice_ms);
    std::unique_ptr<transport::Socket> socket;
    const Status dialed = dialer->Dial(candidate, slice, &socket);
    if (IsOk(dialed) && socket != nullptr) {
      std::lock_guard<std::mutex> lock(shared.mu);
      // 第二条也连上了？留着第一条，第二条当场关闭（socket 析构），不留半开连接。
      if (!shared.decided) {
        shared.decided = true;
        shared.cancel.store(true);
        shared.winner_index = index;
        shared.winner_socket = std::move(socket);
        shared.statuses[static_cast<std::size_t>(index)] = Status::Ok;
        shared.trace[static_cast<std::size_t>(index)] = "connected";
        --shared.remaining;
      }
      shared.cv.notify_all();
      return;
    }
    if (dialed == Status::Timeout) {
      continue;
    }
    // 只有身份/策略类失败才中止整轮：pin 不符、证书链不全都不是"这条候选不可达"，
    // 而是"这台设备不对"，换下一条继续拨会把身份错误洗成"连不上"（CREW 2026-11-26 的老路）。
    // 连接被拒 / 对端不可达（IoError）是正常的"这条死了"，继续跑剩下的候选。
    // InvalidArgument 也归"这条候选参数坏"（如主机名解析不了/过长）：它是单条候选的
    // 属性，不是设备身份，不能一票否决其余可用候选（NYCD-350 F-06）。
    const bool fatal = dialed == Status::PinMismatch || dialed == Status::ChainIncomplete;
    if (!fatal) {
      // 连接被拒 / 对端不可达：这条候选到此为止（不再在预算里反复重连），
      // 其余候选照跑。全部死了才由主线程收尾。
      bool notify = false;
      RecordFinished(shared, index, dialed, std::string("failed ") + StatusName(dialed), notify);
      if (notify) {
        shared.cv.notify_all();
      }
      return;
    }
    {
      std::lock_guard<std::mutex> lock(shared.mu);
      if (!shared.decided) {
        shared.decided = true;
        shared.aborted = true;
        shared.abort_status = dialed;
        shared.cancel.store(true);
        shared.trace[static_cast<std::size_t>(index)] =
            std::string("failed ") + StatusName(dialed);
        --shared.remaining;
      }
    }
    shared.cv.notify_all();
    return;
  }
}

// 产品拨号器：只拨 TCP（身份校验不在竞速里做，理由见头文件）。
class TransportDialer final : public CandidateDialer {
 public:
  Status Dial(const protocol::Candidate& candidate, std::uint32_t budget_ms,
              std::unique_ptr<transport::Socket>* out) override {
    transport::Endpoint endpoint{};
    if (candidate.addr.empty() || candidate.addr.size() >= sizeof(endpoint.host)) {
      return Status::InvalidArgument;
    }
    std::memcpy(endpoint.host, candidate.addr.c_str(), candidate.addr.size() + 1);
    endpoint.port = candidate.port;
    transport::Socket* raw = nullptr;
    const Status dialed = transport::Dial(endpoint, budget_ms, &raw);
    if (!IsOk(dialed) || raw == nullptr) {
      return IsOk(dialed) ? Status::IoError : dialed;
    }
    out->reset(raw);
    return Status::Ok;
  }
};

}  // namespace

std::unique_ptr<CandidateDialer> CreateTransportDialer() {
  return std::make_unique<TransportDialer>();
}

bool IsPrivateOrNat(std::string_view addr) {
  unsigned char octets[4]{};
  if (!ParseIpv4Dotted(addr, octets)) {
    return false;
  }
  if (octets[0] == 10) {
    return true;
  }
  if (octets[0] == 172 && octets[1] >= 16 && octets[1] <= 31) {
    return true;
  }
  if (octets[0] == 192 && octets[1] == 168) {
    return true;
  }
  // 169.254.0.0/16：APIPA（没有 DHCP 时的自赋地址），只在同一链路内可见。
  if (octets[0] == 169 && octets[1] == 254) {
    return true;
  }
  // 100.64.0.0/10：运营商级 NAT。公网不可达，但**也不是**局域网 ——
  // 这就是「端口映射拿到了映射却仍然连不上」的形态（wan_map=cgnat）。
  if (octets[0] == 100 && octets[1] >= 64 && octets[1] <= 127) {
    return true;
  }
  return false;
}

bool InSameSubnet(std::string_view candidate, const std::vector<LocalV4>& local) {
  unsigned char remote[4]{};
  if (!ParseIpv4Dotted(candidate, remote)) {
    return false;
  }
  const unsigned remote_value = (static_cast<unsigned>(remote[0]) << 24) |
                                (static_cast<unsigned>(remote[1]) << 16) |
                                (static_cast<unsigned>(remote[2]) << 8) |
                                static_cast<unsigned>(remote[3]);
  for (const LocalV4& entry : local) {
    unsigned char mine[4]{};
    if (!ParseIpv4Dotted(entry.addr, mine)) {
      continue;
    }
    const unsigned my_value = (static_cast<unsigned>(mine[0]) << 24) |
                              (static_cast<unsigned>(mine[1]) << 16) |
                              (static_cast<unsigned>(mine[2]) << 8) |
                              static_cast<unsigned>(mine[3]);
    const unsigned bits = entry.prefix > 32 ? 32 : entry.prefix;
    const unsigned mask = bits == 0 ? 0u : (0xFFFFFFFFu << (32 - bits));
    if ((my_value & mask) == (remote_value & mask)) {
      return true;
    }
  }
  return false;
}

CandidateAssessment AssessCandidate(const protocol::Candidate& candidate,
                                    const std::vector<LocalV4>& local) {
  CandidateAssessment assessment;
  if (candidate.addr.empty() || candidate.port == 0) {
    assessment.reason = "候选缺地址或端口（" + EndpointText(candidate) + "）";
    return assessment;
  }
  if (IsWildcardText(candidate.addr)) {
    assessment.reason = "通配地址 " + candidate.addr + " 只能连到本机自己";
    return assessment;
  }
  // Endpoint::host 是 char[64]：装不下的候选在拨号层必然返回 InvalidArgument。
  // 在归类阶段就判不可用，既不浪费一次拨号，也不会让失败文案把它写成"网络不通"
  // （合法 DNS 名最长 253 字符，被控端上报的主机名可能超过 63）。
  if (candidate.addr.size() >= sizeof(transport::Endpoint::host)) {
    assessment.reason = "地址过长（≥64 字节），拨号层装不下：" + EndpointText(candidate);
    return assessment;
  }
  // 中继候选是**另一条腿**（服务器分配的中继入口），不参与"同网段/公网"的地址判定：
  // 它的可达性由服务器保证，判据只有"拨得通吗"。
  if (candidate.kind == "relay") {
    assessment.family = CandidateFamily::kRelay;
    assessment.reason = "中继候选";
    return assessment;
  }
  unsigned char octets[4]{};
  if (!ParseIpv4Dotted(candidate.addr, octets)) {
    // 主机名与 IPv6 字面量：没有网段可比，按公网候选拨（旧被控端会报机器名）。
    // 例外只有两个"必然连错对象"的形态：本机回环与链路本地。
    if (candidate.addr == "::1" || candidate.addr == "localhost") {
      assessment.reason = "回环地址 " + candidate.addr + " 是被控端自己的本机地址";
      return assessment;
    }
    if (candidate.addr.rfind("fe80", 0) == 0 || candidate.addr.rfind("FE80", 0) == 0) {
      assessment.reason = "链路本地 IPv6 " + candidate.addr + " 只在被控端所在的链路内可见";
      return assessment;
    }
    assessment.family = CandidateFamily::kWan;
    assessment.reason = "按公网候选处理（非 IPv4 地址或主机名）";
    return assessment;
  }
  if (IsIpv4Loopback(octets)) {
    // 回环候选只在本机自测时成立（被控端用 --advertise 127.0.0.1）。判据与本机是否
    // 带一块回环网卡一致：没有回环就拨它等于拨自己。
    bool local_loopback = false;
    for (const LocalV4& entry : local) {
      unsigned char mine[4]{};
      local_loopback = local_loopback || (ParseIpv4Dotted(entry.addr, mine) && mine[0] == 127);
    }
    if (!local_loopback) {
      assessment.reason = "回环地址 " + candidate.addr + " 是被控端自己的本机地址";
      return assessment;
    }
    assessment.family = CandidateFamily::kWan;
    assessment.reason = "回环地址（仅本机自测可连）";
    return assessment;
  }
  if (IsNonUnicast(octets)) {
    assessment.reason = "组播/保留地址 " + candidate.addr + " 没有单播对端";
    return assessment;
  }
  if (IsPrivateOrNat(candidate.addr)) {
    if (InSameSubnet(candidate.addr, local)) {
      assessment.family = CandidateFamily::kLan;
      assessment.reason = "与本机同一网段";
    } else {
      assessment.reason = "私有地址 " + candidate.addr + "，" + JoinLocal(local) + "，不在它的网段内";
    }
    return assessment;
  }
  assessment.family = CandidateFamily::kWan;
  assessment.reason = "公网地址";
  return assessment;
}

std::string CandidateFailureMessage(const std::vector<protocol::Candidate>& candidates,
                                    const std::vector<LocalV4>& local) {
  std::string private_out_of_subnet;
  std::string public_candidates;
  bool has_usable = false;
  for (const protocol::Candidate& candidate : candidates) {
    const CandidateAssessment assessment = AssessCandidate(candidate, local);
    if (assessment.family != CandidateFamily::kUnusable) {
      has_usable = true;
      if (assessment.family == CandidateFamily::kWan && public_candidates.empty()) {
        public_candidates = EndpointText(candidate);
      }
      continue;
    }
    if (private_out_of_subnet.empty() && IsPrivateOrNat(candidate.addr)) {
      private_out_of_subnet = EndpointText(candidate);
    }
  }
  if (candidates.empty()) {
    return "被控端没有公布任何候选地址（可能刚重启、配对码已用，或还在注册中）："
           "确认被控端仍在运行且配对码有效后重试。";
  }
  if (!has_usable) {
    if (!private_out_of_subnet.empty()) {
      return "被控端只公布了局域网地址 " + private_out_of_subnet + "，而" + JoinLocal(local) +
             "，不在它的网段内，直连必然超时。"
             "两条出路：①连到同一个 WiFi（同一个局域网）后重连；"
             "②让被控端启用中继（主控端加 --via-relay）——被控端那边路由器不允许自动端口映射"
             "（UPnP/PCP/NAT-PMP 关闭）或运营商是 CGNAT 时，直连打不进来。";
    }
    return "被控端公布的候选都被判为不可拨（回环、通配或地址非法）："
           "让被控端用 --advertise <它对外可达的 IP[:端口]> 重新登记，或启用中继后重连。";
  }
  if (public_candidates.empty()) {
    return "局域网候选 " + private_out_of_subnet +
           " 没连上（1 秒内无应答）：它可能不在线，或你在另一个网络。"
           "若要跨网络直连，被控端必须在路由器上把监听端口映射到公网"
           "（开 UPnP/PCP/NAT-PMP，或手写端口映射；运营商 CGNAT 下做不到），"
           "否则请用中继（主控端加 --via-relay）。";
  }
  return "公网候选 " + public_candidates +
         " 也没连上（2 秒预算）：检查路由器上的端口映射是否还在、被控端是否换了外网端口；"
         "映射不可用时请用中继（主控端加 --via-relay）或在路由器上把端口映射到公网。";
}

namespace {

// 单条候选失败的人话归类：用户看不懂"Timeout / IoError"，但看得懂"端口不通"。
std::string ExplainFailure(Status status) {
  switch (status) {
    case Status::Timeout:
      return "超时，端口不通（被控端没在监听、路由器没做端口映射，或被防火墙拦了）";
    case Status::IoError:
      return "连接被拒（对端端口没有服务在听）";
    case Status::NotFound:
      return "没有结果";
    case Status::AccessDenied:
      return "被拒绝（权限或策略）";
    case Status::InvalidArgument:
      return "地址/端口非法";
    default:
      return std::string(StatusName(status));
  }
}

std::string SummarizeFailure(const std::vector<protocol::Candidate>& candidates,
                             const std::vector<LocalV4>& local,
                             const std::vector<Status>& statuses) {
  std::string text = "没有一条候选能连上：";
  bool has_public = false;
  for (std::size_t index = 0; index < candidates.size(); ++index) {
    const CandidateAssessment assessment = AssessCandidate(candidates[index], local);
    if (assessment.family == CandidateFamily::kUnusable) {
      text += "\n" + EndpointText(candidates[index]) + "：没拨（" + assessment.reason + "）";
      continue;
    }
    if (assessment.family != CandidateFamily::kLan) {
      has_public = true;
    }
    text += "\n" + EndpointText(candidates[index]) +
            (assessment.family == CandidateFamily::kLan ? "（局域网）" : "（公网/中继）") + "：" +
            ExplainFailure(index < statuses.size() ? statuses[index] : Status::NotFound);
  }
  text += "\n为什么：";
  text += has_public ? "直连和兜底候选都拨不通（路由器映射不在、被控端换端口，或对端离线）。"
                     : "被控端没有公布任何公网可达地址——家里路由器不允许自动端口映射"
                       "（UPnP/PCP/NAT-PMP 关闭），或者运营商是 CGNAT，公网打不进来。";
  text += "该做什么：① 连到同一个 WiFi 后重连；② 让被控端启用中继（主控端加 --via-relay）；"
          "③ 或在路由器上把被控端的监听端口映射到公网（需要公网 IP，不是 CGNAT）。";
  return text;
}

}  // namespace

RaceResult RaceCandidates(const std::vector<protocol::Candidate>& candidates,
                          const std::vector<LocalV4>& local, const RaceOptions& options,
                          CandidateDialer* dialer) {
  RaceResult result;
  const auto start = std::chrono::steady_clock::now();
  if (dialer == nullptr) {
    result.status = Status::InvalidArgument;
    result.message = "内部错误：竞速没有拨号器";
    return result;
  }

  struct Attempt {
    int index;
    CandidateFamily family;
    protocol::Candidate candidate;
  };
  std::vector<Attempt> attempts;
  bool has_lan = false;
  for (std::size_t index = 0; index < candidates.size(); ++index) {
    const CandidateAssessment assessment = AssessCandidate(candidates[index], local);
    switch (assessment.family) {
      case CandidateFamily::kLan:
        has_lan = true;
        attempts.push_back(Attempt{static_cast<int>(index), assessment.family, candidates[index]});
        break;
      case CandidateFamily::kWan:
      case CandidateFamily::kRelay:
        attempts.push_back(Attempt{static_cast<int>(index), assessment.family, candidates[index]});
        break;
      case CandidateFamily::kUnusable:
        break;
    }
  }

  if (attempts.empty()) {
    result.status = Status::NotFound;
    result.message = CandidateFailureMessage(candidates, local);
    result.elapsed_ms = ElapsedMs(start);
    return result;
  }

  // 先排局域网（同网段），再排公网；同族内按 priority 降序（服务器给的顺序作稳定序）。
  std::stable_sort(attempts.begin(), attempts.end(), [](const Attempt& left, const Attempt& right) {
    if (left.family != right.family) {
      return left.family == CandidateFamily::kLan;
    }
    return left.candidate.priority > right.candidate.priority;
  });

  const std::size_t total = candidates.size();
  Shared shared;
  shared.trace.assign(total, "");
  shared.statuses.assign(total, Status::NotFound);
  shared.remaining = static_cast<int>(attempts.size());

  std::vector<std::thread> threads;
  threads.reserve(attempts.size());
  for (const Attempt& attempt : attempts) {
    const bool stagger = attempt.family != CandidateFamily::kLan && has_lan;
    const std::uint32_t delay = stagger ? options.stagger_ms : 0;
    const std::uint32_t budget =
        attempt.family == CandidateFamily::kLan ? options.lan_budget_ms : options.wan_budget_ms;
    threads.emplace_back(DialLoop, std::ref(shared), attempt.index, attempt.candidate, delay,
                         budget, std::cref(options), dialer, start);
  }

  {
    std::unique_lock<std::mutex> lock(shared.mu);
    // 上限 = 最晚发起 + 该族预算，再加一个 slice 的收尾余量。它是**安全网**：
    // 正常路径由每个线程自己按预算收工，永远不会走到这里。
    const std::uint64_t total_budget_ms = options.total_budget_ms;
    shared.cv.wait_for(lock, std::chrono::milliseconds(total_budget_ms),
                       [&shared] { return shared.decided || shared.remaining == 0; });
  }
  shared.cancel.store(true);
  for (std::thread& thread : threads) {
    thread.join();
  }

  for (std::size_t index = 0; index < total; ++index) {
    if (shared.trace[index].empty()) {
      shared.trace[index] = "no result";
    }
    const CandidateAssessment assessment = AssessCandidate(candidates[index], local);
    const char* family = "unusable";
    switch (assessment.family) {
      case CandidateFamily::kLan:
        family = "lan";
        break;
      case CandidateFamily::kWan:
        family = "wan";
        break;
      case CandidateFamily::kRelay:
        family = "relay";
        break;
      case CandidateFamily::kUnusable:
        break;
    }
    result.trace.push_back("candidate=" + EndpointText(candidates[index]) +
                           " family=" + family + " result=" + shared.trace[index] +
                           " reason=" + assessment.reason);
  }

  result.elapsed_ms = ElapsedMs(start);
  if (shared.decided && !shared.aborted && shared.winner_socket != nullptr) {
    result.status = Status::Ok;
    result.winner = candidates[static_cast<std::size_t>(shared.winner_index)];
    result.socket = std::move(shared.winner_socket);
    return result;
  }
  if (shared.aborted) {
    result.status = shared.abort_status;
    // 身份/策略类失败必须原样上抛：调用方按它给出「证书不匹配」而不是「连不上」。
    result.message = std::string("拨号被拒（") + StatusName(shared.abort_status) +
                     "），不是网络抖动：按日志里的状态名排查，不要重试。";
    return result;
  }
  result.status = Status::Timeout;
  result.message = SummarizeFailure(candidates, local, shared.statuses);
  return result;
}

}  // namespace net
}  // namespace nycdesk
