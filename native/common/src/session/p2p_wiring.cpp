// 打洞接线的唯一实现；取舍见 p2p_wiring.hpp，这里只落顺序与失败原因。

#include "nycdesk/session/p2p_wiring.hpp"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace nycdesk {
namespace session {
namespace {

std::string WithNext(std::string reason) { return reason + kNextLevelSuffix; }

std::string AddressText(const transport::UdpAddress& address) {
  char buffer[96] = {0};
  std::snprintf(buffer, sizeof(buffer), "%s:%u", address.host, static_cast<unsigned>(address.port));
  return buffer;
}

bool SameAddress(const transport::UdpAddress& a, const transport::UdpAddress& b) {
  return a.port == b.port && std::string_view(a.host) == std::string_view(b.host);
}

}  // namespace

std::unique_ptr<transport::UdpSocket> OpenPunchSocket(std::uint16_t bind_port) {
  transport::UdpSocket* raw = nullptr;
  if (!IsOk(transport::OpenUdpSocket("0.0.0.0", bind_port, &raw))) {
    return nullptr;
  }
  return std::unique_ptr<transport::UdpSocket>(raw);
}

LinkFacts PunchLinkFacts(const PunchAttempt& attempt) {
  LinkFacts facts;
  transport::UdpAddress local = attempt.mapping.mapped;
  if (!local.valid() && !attempt.self.local_addr.empty()) {
    local.port = attempt.self.local_port;
    std::snprintf(local.host, sizeof(local.host), "%s", attempt.self.local_addr.c_str());
  }
  facts.local = transport::UdpAddressText(local);
  if (attempt.stream != nullptr) {
    facts.remote = transport::UdpAddressText(attempt.stream->peer());
  }
  facts.rtt_ms = attempt.stats.rtt_ms;
  return facts;
}

std::vector<transport::UdpAddress> BuildStunCandidates(
    const std::vector<transport::UdpAddress>& configured, std::string_view signaling_host,
    std::size_t max_candidates) {
  std::vector<transport::UdpAddress> ordered = configured;
  const auto append_host = [&ordered](std::string_view host) {
    if (host.empty()) {
      return;
    }
    transport::UdpAddress address;
    std::snprintf(address.host, sizeof(address.host), "%.*s", static_cast<int>(host.size()), host.data());
    address.port = 3478;
    ordered.push_back(address);
  };
  // 信令服务与打洞端口通常在同一台机器上（用户自建就是这样），所以信令主机自己也是一项候选：
  // 它没开 3478 时只白等一拍 500ms，开了就直接省掉一次跨境探测。
  append_host(signaling_host);
  append_host(kFallbackStunHost);

  // 去重**在截断之前**：同一个地址占两个名额会白白少试一个真实候选。
  std::vector<transport::UdpAddress> unique;
  for (const transport::UdpAddress& address : ordered) {
    if (!address.valid()) {
      continue;
    }
    bool seen = false;
    for (const transport::UdpAddress& kept : unique) {
      if (SameAddress(kept, address)) {
        seen = true;
        break;
      }
    }
    if (!seen) {
      unique.push_back(address);
    }
  }
  if (unique.size() > max_candidates) {
    unique.resize(max_candidates);
  }
  return unique;
}

StunChainResult ProbeStunChain(transport::UdpSocket& socket,
                               const std::vector<transport::UdpAddress>& candidates,
                               std::uint32_t timeout_ms, Clock& clock,
                               const std::atomic<bool>* cancel) {
  StunChainResult chain;
  std::string tried;
  std::string previous;
  std::string previous_reason;
  for (std::size_t index = 0; index < candidates.size(); ++index) {
    // 换了目标之前先看一眼：串三个候选就是两秒多，那段时间正是一个已经没人要的
    // 打洞线程会挡在会话建立前面的时长。
    if (cancel != nullptr && cancel->load()) {
      chain.mapping.detail = "打洞已取消（另一条腿先成）";
      chain.line = "stun=cancelled";
      return chain;
    }
    const transport::UdpAddress& target = candidates[index];
    chain.mapping = transport::ProbeReflexiveAddress(socket, target, timeout_ms, clock, cancel);
    if (!tried.empty()) {
      tried += ",";
    }
    tried += AddressText(target);
    if (chain.mapping.ok) {
      chain.used_index = index + 1;
      chain.line = "stun=" + AddressText(target);
      if (!previous.empty()) {
        chain.line += "(fallback#" + std::to_string(chain.used_index) + " from=" + previous +
                      " reason=" + previous_reason + ")";
      } else {
        chain.line += std::string_view(target.host) == std::string_view(kFallbackStunHost) ? "(default)"
                                                                                           : "(config)";
      }
      return chain;
    }
    previous = AddressText(target);
    // 与 Android 侧 StunTargets/StunProbe 用同一套词：地址本身就不合法才算 bad_target，
    // 否则一律 unreachable —— 用户要能拿这个词去查端口/安全组，而不是读到一句新造的措辞。
    previous_reason = target.valid() ? "unreachable" : "bad_target";
  }

  // 全失败：把**最后一项**的原始 detail 带上。"都不通"对用户没用，最后那句才指向去改什么。
  chain.used_index = 0;
  chain.line = "stun=none tried=" + tried;
  std::string detail = chain.mapping.detail;
  for (char& ch : detail) {
    // 10/13 = \n / \r：这两个字符混进日志会把一行拆成两行，引号会把格式搞坏。
    if (ch == '"' || ch == static_cast<char>(10) || ch == static_cast<char>(13)) {
      ch = ' ';
    }
  }
  if (!detail.empty()) {
    chain.line += " detail=\"" + detail + "\"";
  }
  return chain;
}

transport::PunchPeer ToPunchPeer(const protocol::PunchEndpoint& endpoint, const char* peer_local_addr) {
  transport::PunchPeer peer;
  peer.supports = endpoint.supports;
  peer.mapping = endpoint.mapping;
  if (!endpoint.observed_addr.empty() && endpoint.observed_port != 0) {
    transport::UdpAddress observed;
    std::snprintf(observed.host, sizeof(observed.host), "%s", endpoint.observed_addr.c_str());
    observed.port = endpoint.observed_port;
    peer.observed = observed;
  }
  // schema_rev 25：端点自带本机地址时以它为准，老对端不发（空串）才退回调用方给的候选地址。
  const char* local_host = !endpoint.local_addr.empty() ? endpoint.local_addr.c_str() : peer_local_addr;
  if (local_host != nullptr && local_host[0] != '\0' && endpoint.local_port != 0) {
    transport::UdpAddress local;
    std::snprintf(local.host, sizeof(local.host), "%s", local_host);
    local.port = endpoint.local_port;
    peer.local = local;
  }
  return peer;
}

protocol::PunchEndpoint MakePunchEndpoint(const transport::UdpAddress& local,
                                          const transport::UdpAddress& observed,
                                          protocol::NatMapping mapping, std::uint64_t ticket,
                                          bool supports) {
  protocol::PunchEndpoint endpoint;
  endpoint.supports = supports;
  endpoint.mapping = mapping;
  endpoint.ticket = ticket;
  if (local.valid()) {
    endpoint.local_port = local.port;
    endpoint.local_addr = local.host;
  }
  if (observed.valid()) {
    endpoint.observed_addr = observed.host;
    endpoint.observed_port = observed.port;
  }
  return endpoint;
}

void StdoutPunchLog(std::string_view line) {
  std::printf("%.*s\n", static_cast<int>(line.size()), line.data());
  std::fflush(stdout);
}

Status RunPunchSource(PunchRole role, PunchExchange& exchange, const PunchWiringConfig& punch,
                      Clock& clock, std::unique_ptr<transport::Socket>* out, std::string* reason,
                      LinkFacts* facts, const PunchObserver& on_punched) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  PunchAttempt attempt = RunPunchExchange(role, exchange, punch, clock, StdoutPunchLog);
  if (attempt.outcome != PunchOutcome::kPunched || attempt.stream == nullptr) {
    if (reason != nullptr) {
      *reason = attempt.reason;
    }
    return Status::IoError;  // 原因已由 p2p_path=udp_failed 一行带出
  }
  if (on_punched) {
    on_punched(attempt);
  }
  if (facts != nullptr) {
    *facts = PunchLinkFacts(attempt);
  }
  *out = std::move(attempt.stream);
  return Status::Ok;
}

PunchAttempt RunPunchExchange(PunchRole role, PunchExchange& exchange,
                              const PunchWiringConfig& config, Clock& clock,
                              const std::function<void(std::string_view)>& log) {
  PunchAttempt attempt;
  // stage= 是给脚本的分辨位：peer = 还没轮到自己开 socket（对端没来 / 对端不支持），
  // socket/stun/exchange = 本端这一段的问题，punch = 真打了但没打通（那一行由 p2p_path 打）。
  const auto give_up = [&](const char* stage, const std::string& reason,
                           bool next_level) -> PunchAttempt {
    attempt.outcome = PunchOutcome::kFallback;
    attempt.reason = next_level ? WithNext(reason) : reason;
    EmitPathLog(log, std::string("p2p_path=udp_failed stage=") + stage + " reason=" + attempt.reason);
    return std::move(attempt);  // 只交出这一次的结论：流（如果有）在上面已搬进 attempt
  };

  // 取消 = 这一局不再有意义。它**不是失败**，所以不走 give_up（那会打一行 udp_failed,
  // 让"中继先成"在日志里看起来像一次网络故障）。
  const auto cancelled = [&config]() {
    return config.cancel != nullptr && config.cancel->load();
  };
  const auto abandon = [&]() -> PunchAttempt {
    attempt.outcome = PunchOutcome::kFallback;
    attempt.reason = "打洞已取消（另一条腿先成）";
    EmitPathLog(log, "p2p_path=udp_cancelled reason=race_lost");
    return std::move(attempt);
  };
  if (cancelled()) {
    return abandon();
  }
  if (!config.open_socket) {
    return give_up("socket", "UDP 打洞不可用：本端没有 UDP socket 工厂（平台不支持）", true);
  }

  protocol::PunchEndpoint peer_endpoint;
  bool have_peer = false;

  const auto take_offer = [&](const protocol::SignalingPunchOffer& offer) {
    if (!config.session_id.empty() && !offer.session_id.empty() &&
        offer.session_id != config.session_id) {
      return false;
    }
    peer_endpoint = offer.endpoint;
    return true;
  };

  if (role == PunchRole::kHost) {
    protocol::SignalingPunchOffer offer;
    const Status waited = exchange.WaitPeerOffer(&offer, config.peer_wait_ms);
    if (waited == Status::Timeout) {
      // 这一句必须说清"没人要打洞"而不是"我打洞失败了"：被控端不主动开 UDP 是设计，
      // 把"对端还没来"写成"打洞超时"会让排障的人去查 NAT。
      return give_up("peer", "没有收到对端的打洞请求（punch_offer）：本端不主动开 UDP", true);
    }
    if (!IsOk(waited)) {
      return give_up("peer", std::string("读取对端 punch_offer 失败（") + StatusName(waited) + "）", true);
    }
    if (!take_offer(offer)) {
      return give_up("peer", "对端 punch_offer 的 session_id 与本次会话不一致", true);
    }
    have_peer = true;
    // 对端明说自己不支持打洞：连端口都不用开。放在开 socket 之前，是因为"开一个端口、
    // 问一次 STUN、再打 3 秒"会让一次注定失败的尝试看起来像一次网络故障。
    if (!peer_endpoint.supports) {
      return give_up("peer", "对端不支持 UDP 打洞（punch_offer.supports=false）", true);
    }
  }

  if (cancelled()) {
    return abandon();
  }
  transport::UdpSocket* raw = config.open_socket(config.bind_port).release();
  std::unique_ptr<transport::UdpSocket> socket(raw);
  if (socket == nullptr) {
    return give_up("socket", "UDP 打洞不可用：本端开不出 UDP socket（端口被占或平台不支持）", true);
  }

  transport::UdpAddress local;
  local.port = socket->bound_port();
  // 没配置本端 LAN 地址时**不**报 local（host 留空）：报 0.0.0.0 会让对端把一个
  // "看起来像地址"的目标当成候选去打完 3 秒预算（NYCD-164 的现场缺陷）。
  if (!config.self_local_host.empty()) {
    std::snprintf(local.host, sizeof(local.host), "%s", config.self_local_host.c_str());
  }

  // 先报一次"我在这里、我要打洞"，再问 STUN（NYCD-166）。
  //
  // 两端的 STUN 链在真机上可能各要 2~3 秒（候选逐个 500–800ms 超时）。以前顺序是
  // 探测完才 SubmitSelf，于是对端从收到 offer 起只剩"我的探测时长"做它自己的探测：
  // 本机实测宿主 `打洞超时 3000ms、收到 0 个探测`、主控端 `punch_offer 超时`。
  // 先交端点（observed 留空）让对端的 STUN 与自己并行，探测完再拿带映射的那一份覆盖
  // 提交 —— 服务端对重复提交是覆盖 + 再转推，主控端本来就该重交。
  if (role == PunchRole::kClient && config.ticket != 0) {
    protocol::SignalingPunchOffer early{};
    early.session_id = config.session_id;
    early.endpoint = MakePunchEndpoint(local, transport::UdpAddress{},
                                       protocol::NatMapping::Unknown, config.ticket, true);
    protocol::SignalingPunchReply early_reply{};
    if (IsOk(exchange.SubmitSelf(early, &early_reply, config.punch.timeout_ms)) &&
        early_reply.matched) {
      // 服务器回的是"对端此刻的端点"，已经按本会话过滤，不需要再过 take_offer。
      peer_endpoint = early_reply.peer;
      have_peer = true;
    }
  }

  // STUN 只回答"我是谁"。它不通不让整级失败 —— 还有 local 那条路（同 NAT 内）。
  //
  // 候选链而不是单目标（NYCD-158）：用户自建的信令机实测只有 8443/TCP 通、3478/UDP 不回包，
  // 单目标实现会让整条打洞先白等一轮 STUN 超时，再在日志里表现为"对端不可达"。
  // 空链退回 stun_server：老配置与测试都只给一项。
  std::vector<transport::UdpAddress> candidates = config.stun_candidates;
  if (candidates.empty() && config.stun_server.valid()) {
    candidates.push_back(config.stun_server);
  }
  if (!candidates.empty()) {
    const StunChainResult chain =
        ProbeStunChain(*socket, candidates, config.stun_timeout_ms, clock, config.cancel);
    if (cancelled()) {
      return abandon();
    }
    attempt.mapping = chain.mapping;
    attempt.stun_line = chain.line;
    // 一行进日志、与控制端面板同格式：换过目标就写清用的是哪个、前一个为什么跳过。
    EmitPathLog(log, chain.line);
  }
  const std::uint64_t ticket = config.ticket != 0 ? config.ticket : (have_peer ? peer_endpoint.ticket : 0);
  attempt.self = MakePunchEndpoint(local, attempt.mapping.mapped, attempt.mapping.mapping, ticket, true);

  if (cancelled()) {
    return abandon();
  }
  protocol::SignalingPunchOffer self_offer;
  self_offer.session_id = config.session_id;
  self_offer.endpoint = attempt.self;
  protocol::SignalingPunchReply reply;
  const Status submitted = exchange.SubmitSelf(self_offer, &reply, config.punch.timeout_ms);
  if (!IsOk(submitted)) {
    return give_up("exchange", std::string("提交本端打洞端点失败（") + StatusName(submitted) + "）", true);
  }
  if (reply.matched) {
    // 服务器手上的对端端点比转推过来的那条更新（对端可能刚换了端口/票据）。
    peer_endpoint = reply.peer;
    have_peer = true;
  }

  if (role == PunchRole::kClient && !have_peer) {
    protocol::SignalingPunchOffer offer;
    const Status waited = exchange.WaitPeerOffer(&offer, config.punch.timeout_ms);
    if (waited == Status::Timeout) {
      return give_up("peer", "对端没有提交打洞端点（punch_offer 超时）", true);
    }
    if (!IsOk(waited)) {
      return give_up("peer", std::string("读取对端 punch_offer 失败（") + StatusName(waited) + "）", true);
    }
    if (!take_offer(offer)) {
      return give_up("peer", "对端 punch_offer 的 session_id 与本次会话不一致", true);
    }
    have_peer = true;
  }

  if (!have_peer) {
    return give_up("peer", "对端没有提交打洞端点（punch_offer 未到）", true);
  }
  attempt.peer = peer_endpoint;
  if (!peer_endpoint.supports) {
    return give_up("peer", "对端不支持 UDP 打洞（punch_offer.supports=false）", true);
  }

  UdpPathRequest request;
  request.socket = std::move(socket);
  request.peer = ToPunchPeer(peer_endpoint,
                             config.peer_local_addr.empty() ? nullptr : config.peer_local_addr.c_str());
  request.ticket = ticket;
  request.punch = config.punch;
  request.stream = config.stream;
  request.cancel = config.cancel;

  UdpPathResult result = config.run_punch
                             ? config.run_punch(std::move(request), clock, log)
                             : OpenUdpPath(std::move(request), clock, log);
  attempt.stats = result.stats;
  if (result.cancelled) {
    // 这一级自己已经打了 udp_cancelled 一行，这里只把结论原样交上去。
    attempt.outcome = PunchOutcome::kFallback;
    attempt.reason = result.reason;
    return attempt;
  }
  if (!result.punched) {
    // 这一级自己的失败行已由 OpenUdpPath 打出（带 failure= 与 reason=），这里不重复打，
    // 但要把它原样交上去 —— 调用方靠 fallback_required 换路。
    attempt.outcome = PunchOutcome::kFallback;
    attempt.reason = result.reason;
    return attempt;
  }
  attempt.outcome = PunchOutcome::kPunched;
  attempt.reason = result.reason;
  attempt.stream = std::move(result.stream);
  return attempt;
}

}  // namespace session
}  // namespace nycdesk
