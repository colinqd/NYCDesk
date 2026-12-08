#include "nycdesk/signaling/session_bootstrap.hpp"

#include <chrono>
#include <string>
#include <utility>
#include <vector>

#include "nycdesk/net/candidate_race.hpp"
#include "nycdesk/platform/device_identity.hpp"
#include "nycdesk/session/candidate_reach.hpp"
#include "nycdesk/session/relay_grant.hpp"
#include "nycdesk/transport/net_local.hpp"

namespace nycdesk {
namespace signaling {
namespace {

std::uint64_t NowMs() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

// 本机网段视图：候选"值得不值得拨"的输入。枚举走 common 的 net_local，与宿主侧同一份实现。
std::vector<net::LocalV4> LocalView() {
  std::vector<transport::LocalIpv4> found;
  (void)transport::EnumerateLocalIpv4(&found);
  std::vector<net::LocalV4> local;
  local.reserve(found.size());
  for (const transport::LocalIpv4& entry : found) {
    local.push_back(net::LocalV4{entry.addr, entry.prefix});
  }
  return local;
}

// 失败收尾：阶段、Status 与服务端错误码一起落进结果，分类只走 bootstrap_outcome 那一份。
Status Fail(BootstrapResult* result, BootstrapStage stage, Status status,
            const protocol::SignalingError& server_error) {
  result->stage = stage;
  result->status = status;
  result->server_error = server_error;
  result->failure = ClassifySignalingFailure(stage, status, server_error.code);
  return status;
}

// 候选里优先级最高的一条（与 CLI 同一条规则：priority 大者优先，空地址/0 端口跳过）。
const protocol::Candidate* BestCandidate(const std::vector<protocol::Candidate>& candidates) {
  const protocol::Candidate* best = nullptr;
  for (const protocol::Candidate& candidate : candidates) {
    if (candidate.addr.empty() || candidate.port == 0) {
      continue;
    }
    if (best == nullptr || candidate.priority > best->priority) {
      best = &candidate;
    }
  }
  return best;
}

}  // namespace

Status ResolveViaSignaling(const BootstrapRequest& request, BootstrapResult* result) {
  if (result == nullptr) {
    return Status::InvalidArgument;
  }
  *result = BootstrapResult{};
  SignalingFailure why = SignalingFailure::kNone;
  if (!ValidateSignalingArguments(request.host, request.port, request.pair_code,
                                  request.spki_pin_sha256_hex, &why)) {
    result->stage = BootstrapStage::kNone;
    result->status = Status::InvalidArgument;
    result->failure = why;
    return result->status;
  }

  result->device_id = request.device_id;
  result->session_id = request.session_id;
  if (result->session_id.empty()) {
    result->session_id = "nycdesk-sess-" + std::to_string(NowMs());
  }

  auto client = std::make_shared<Client>();
  result->client = client;
  const Status dialed = DialSignaling(client.get(), request.host.c_str(), request.port,
                                      request.spki_pin_sha256_hex, request.dial_timeout_ms);
  if (!IsOk(dialed)) {
    return Fail(result, BootstrapStage::kDial, dialed, client->last_error());
  }
  // 中继授权是推送语义（服务器把票推给会话两端），一请求一回复的读循环收不到它。
  // 泵一旦启动就是这条连接唯一的读者，之后所有 RPC 都改由泵分发回复。
  const Status pumped = client->StartPushPump();
  if (!IsOk(pumped)) {
    return Fail(result, BootstrapStage::kDial, pumped, client->last_error());
  }

  // 这次要不要走中继。首次由候选可达性判定，重连沿用调用方的强制位（码已消费，不再 lookup）。
  bool relay_wanted = request.force_relay;

  // 首次才 lookup：配对码一次性已消费，换票/重连沿用第一次拿到的 device_id。
  if (result->device_id.empty()) {
    protocol::SignalingLookup lookup{};
    lookup.code = request.pair_code;
    protocol::SignalingLookupReply reply{};
    const std::uint64_t lookup_started = NowMs();
    const Status looked_up = client->Lookup(lookup, &reply);
    result->lookup_ms = NowMs() - lookup_started;
    if (!IsOk(looked_up)) {
      return Fail(result, BootstrapStage::kLookup, looked_up, client->last_error());
    }
    result->device_id = reply.device.device_id;
    // 会话身份（schema_rev 15）：被控端在 register 时上报了它自己会话证书的 SPKI，
    // 服务器在 lookup_reply 里原样回传。前提是这一跳走的是已按 CA pin 校验的信令通道；
    // 服务器本身可以替换它 —— 这是服务器可信模型，与 CLI 同一口径。
    if (!reply.device.session_pin.empty()) {
      result->session_pin = reply.device.session_pin;
      result->session_pin_from_lookup = true;
    }
    result->displays = reply.device.displays;
    result->displays_known = true;
    result->candidates_total = reply.candidates.size();

    const protocol::Candidate* best = BestCandidate(reply.candidates);
    if (best == nullptr) {
      // 码有效但没有任何地址：被控端刚下线（注册记录被 Sweep 清掉）或它没上报候选。
      // 这与"码不对"是两件事，服务端只回 lookup_reply，所以判据只能在这里。
      result->stage = BootstrapStage::kCandidate;
      result->status = Status::NotFound;
      result->failure = SignalingFailure::kDeviceNotRegistered;
      return result->status;
    }
    result->endpoint_host = best->addr;
    result->endpoint_port = best->port;

    if (request.force_relay) {
      // 强制中继不竞速：中继地址由服务器下发，候选在这条路径上只是 endpoint 的兜底值。
      result->transport_choice = "relay";
    } else {
      // 先答**列表级**的问题（NYCD-145）：一条都不值得拨就别拨，直接申请中继；
      // 值得拨才交给竞速（NYCD-146）。两层分开的理由见 candidate_reach.hpp 头注释。
      const std::vector<net::LocalV4> local = LocalView();
      for (const net::LocalV4& entry : local) {
        if (!result->local_view.empty()) {
          result->local_view += ",";
        }
        result->local_view += entry.addr;
      }
      result->candidates_dialable = session::DialableCandidateCount(reply.candidates, local);
      relay_wanted = session::ChooseDirectAttempt(reply.candidates, local) ==
                     session::DirectChoice::kPreferRelay;
      result->transport_choice = relay_wanted ? "relay" : "direct";
      if (!relay_wanted) {
        const std::unique_ptr<net::CandidateDialer> dialer = net::CreateTransportDialer();
        const net::RaceResult raced =
            net::RaceCandidates(reply.candidates, local, net::RaceOptions{}, dialer.get());
        result->race_trace = raced.trace;
        result->race_elapsed_ms = raced.elapsed_ms;
        if (!raced.connected()) {
          result->stage = BootstrapStage::kCandidate;
          result->status = IsOk(raced.status) ? Status::NotFound : raced.status;
          result->failure = ClassifySignalingFailure(BootstrapStage::kCandidate, result->status, {});
          return result->status;
        }
        result->endpoint_host = raced.winner.addr;
        result->endpoint_port = raced.winner.port;
        result->candidate_kind = raced.winner.kind;
      }
    }
  } else {
    // 重连/换票：拨号目标沿用调用方手上那一份（没有 lookup 就没有候选可挑）。
    result->endpoint_host = request.endpoint_host;
    result->endpoint_port = request.endpoint_port;
    result->transport_choice = relay_wanted ? "relay" : "direct";
  }

  // 设备身份（P2.1）：服务端的 TOFU 判定要求"connect 带 pub_key ⟹ 同一条连接上
  // 已注册的公钥逐字节相同"，所以想让绑定生效就必须先 register。
  // 顺序刻意是 lookup → register → connect：register 的记录 TTL 很短（约 9s 无心跳即清），
  // 压在 connect 之前可以把"注册记录过期"这个窗口压到最小。
  const platform::HandshakeIdentity identity =
      platform::LoadHandshakeIdentity(request.identity_dir);
  if (!identity.public_key_spki.empty()) {
    result->identity_present = true;
    protocol::SignalingRegister self{};
    self.device_id = platform::DeviceIdFromFingerprint("nycdesk-viewer", identity.fingerprint_hex);
    self.pub_key = identity.public_key_spki;
    protocol::SignalingRegisterReply self_reply{};
    if (IsOk(client->Register(self, &self_reply))) {
      result->identity_bound = true;
      result->identity_fingerprint = identity.fingerprint_hex;
    } else {
      // 登记失败不能让整条会话失败：主控端的老路径本来就是"不带 pub_key"。
      result->identity_error = client->last_error().code;
    }
  } else {
    result->identity_error = identity.error;
  }

  protocol::SignalingConnect connect{};
  connect.session_id = result->session_id;
  connect.device_id = result->device_id;
  if (result->identity_bound) {
    connect.pub_key = identity.public_key_spki;
  }
  protocol::SignalingConnectReply connect_reply{};
  if (IsOk(client->Connect(connect, &connect_reply))) {
    result->server_session_id = connect_reply.session_id;
  } else {
    const protocol::SignalingError server_error = client->last_error();
    result->identity_changed = result->identity_bound &&
                               (server_error.code == "AUTH_FAILED" ||
                                server_error.code == "IDENTITY_CHANGED");
    Fail(result, BootstrapStage::kConnect, Status::Internal, server_error);
    if (!request.advisory_connect) {
      return result->status;
    }
    // 只有 CLI 会走到这里：connect 失败不挡直连（它只是"这次选了哪台"的登记）。
    // 状态按成功继续，但 identity_changed / server_error 必须留给人看。
    result->status = Status::Ok;
    result->failure = SignalingFailure::kNone;
  }

  if (relay_wanted) {
    protocol::SignalingRelay relay_request{};
    relay_request.session_id = result->session_id;
    protocol::SignalingRelay grant{};
    const Status asked = client->RequestRelay(relay_request, &grant, request.relay_wait_ms);
    if (!IsOk(asked)) {
      const protocol::SignalingError server_error = client->last_error();
      // 自动模式下"服务器没配中继"是部署事实，不是故障：回落直连并**说出来**。
      // 显式强制中继仍然当场失败 —— 用户点名要走中继时，静默改走直连等于骗他。
      const bool server_has_no_relay =
          server_error.code == "RELAY_REQUIRED" || server_error.code == "VERSION_UNSUPPORTED";
      const bool fallback_allowed =
          !request.force_relay && (server_has_no_relay || asked == Status::Timeout);
      if (!fallback_allowed) {
        return Fail(result, BootstrapStage::kRelay, asked, server_error);
      }
      result->relay_refused = server_has_no_relay;
      result->relay_status = asked;
      result->transport_choice = "direct";
    } else {
      std::string grant_error;
      const Status applied =
          session::ApplyAndLogRelayGrant(grant, &result->relay_endpoint, "viewer", &grant_error);
      if (!IsOk(applied)) {
        result->stage = BootstrapStage::kRelay;
        result->status = applied;
        result->failure = SignalingFailure::kRelayUnavailable;
        return result->status;
      }
      result->relay = true;
      result->relay_grant = grant;
      result->transport_choice = "relay";
    }
  }

  result->stage = BootstrapStage::kNone;
  result->status = Status::Ok;
  result->failure = SignalingFailure::kNone;
  return Status::Ok;
}

}  // namespace signaling
}  // namespace nycdesk
