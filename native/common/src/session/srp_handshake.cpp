// E2：会话层 SRP-6a 配对的实现。
//
// 具体线序与时序见头文件注释；这里只补两处容易踩的细节：
//   1) 失败分支（AUTH_FAILED）必须**刷出去**再退出：SendMessage 只是入队，
//      进程直接 return 会让 TCP 关连接时丢掉错误消息，主控只能看到「通道关闭」。
//   2) 宿主收到非 SRP 消息时不能当协议错误：主控的业务消息（Input）可能与握手
//      的最后一拍同 tick 到达，按「丢弃未知、继续等」处理，避免把正常会话打掉。

#include "nycdesk/session/srp_handshake.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/pair_code.hpp"
#include "nycdesk/crypto/random.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"

namespace nycdesk {
namespace session {
namespace {

std::uint64_t NowMs(Clock& clock) { return clock.NowUs() / 1000u; }

// 客户端 nonce 是随机 u64，不是单调序号：滑动窗口会把随机值大量判成 too_old，所以用
// 进程级有界去重集合。跨握手生效（每次连接新建 SrpHostHandshake，实例成员留不住），
// 上限只防无界增长；满了丢最旧的，随机 nonce 撞回旧值的概率可以忽略。
constexpr std::size_t kMaxRememberedClientNonces = 4096;

bool AcceptClientNonce(std::uint64_t nonce) {
  static std::mutex mutex;
  static std::unordered_set<std::uint64_t> seen;
  static std::deque<std::uint64_t> order;
  std::lock_guard<std::mutex> lock(mutex);
  if (!seen.insert(nonce).second) {
    return false;
  }
  order.push_back(nonce);
  if (order.size() > kMaxRememberedClientNonces) {
    seen.erase(order.front());
    order.pop_front();
  }
  return true;
}

// 防重放 nonce 也必须来自 CSPRNG（D-018）；失败即中止握手，不回退弱随机。
Status RandomNonce(std::uint64_t* out) {
  std::uint8_t raw[8] = {0};
  const Status status = crypto::RandomBytes(raw, sizeof(raw));
  if (!IsOk(status)) {
    return status;
  }
  std::uint64_t value = 0;
  for (std::uint8_t byte : raw) {
    value = (value << 8) | byte;
  }
  *out = value == 0 ? 1 : value;
  return Status::Ok;
}

bool HasField(std::string_view body, const char* name) {
  json::Value root;
  if (!IsOk(json::Parse(body, &root)) || !root.IsObject()) {
    return false;
  }
  return root.Find(name) != nullptr;
}

Status SendBody(transport::Channel& channel, Clock& clock, const std::string& text,
                std::uint64_t deadline_ms) {
  const ByteSpan span = MakeSpan(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
  for (;;) {
    const Status sent = channel.SendMessage(span);
    if (sent != Status::Busy) {
      return sent;
    }
    if (NowMs(clock) > deadline_ms) {
      return Status::Timeout;
    }
    (void)channel.Tick(NowMs(clock));
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

// 把已入队的最后一拍尽量写出去（用 Tick 驱动发送，最多 budget_ms），供错误分支使用。
void FlushBriefly(transport::Channel& channel, Clock& clock, std::uint32_t budget_ms) {
  const std::uint64_t start_ms = NowMs(clock);
  std::vector<std::uint8_t> sink;
  while (NowMs(clock) - start_ms < budget_ms) {
    (void)channel.Tick(NowMs(clock));
    while (channel.PollMessage(&sink) == Status::Ok) {
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void StoreBigEndian64(std::uint64_t value, std::vector<std::uint8_t>* out) {
  out->resize(8);
  for (int index = 0; index < 8; ++index) {
    (*out)[static_cast<std::size_t>(index)] =
        static_cast<std::uint8_t>((value >> (56 - 8 * index)) & 0xFFu);
  }
}

std::uint64_t LoadBigEndian64(const std::vector<std::uint8_t>& bytes) {
  std::uint64_t value = 0;
  for (const std::uint8_t byte : bytes) {
    value = (value << 8) | byte;
  }
  return value;
}

SrpOutcome OutcomeFromSend(Status status) {
  return status == Status::Timeout ? SrpOutcome::Timeout : SrpOutcome::ChannelClosed;
}

}  // namespace

bool SrpRequired(std::string_view code) noexcept { return !code.empty(); }

const char* SrpFailureCode(SrpOutcome outcome) noexcept {
  switch (outcome) {
    case SrpOutcome::Ok:
      return "OK";
    // 有码却没拿到 challenge：认证没有通过，不是"不需要认证"（R-12 之前这里返回 OK）。
    case SrpOutcome::AuthDowngrade:
      return "AUTH_FAILED";
    case SrpOutcome::AuthFailed:
      return "AUTH_FAILED";
    case SrpOutcome::ReplayRejected:
      return "SRP_REPLAY_REJECTED";
    case SrpOutcome::ProtocolError:
      return "SRP_PROTOCOL_ERROR";
    case SrpOutcome::Timeout:
      return "SRP_TIMEOUT";
    case SrpOutcome::ChannelClosed:
      return "SRP_CHANNEL_CLOSED";
    case SrpOutcome::PinMismatch:
      return "TLS_PIN_MISMATCH";
    case SrpOutcome::ChainIncomplete:
      return "TLS_CHAIN_INCOMPLETE";
  }
  return "SRP_UNKNOWN";
}

const char* SrpOutcomeName(SrpOutcome outcome) noexcept {
  switch (outcome) {
    case SrpOutcome::Ok:
      return "Ok";
    case SrpOutcome::AuthFailed:
      return "AuthFailed";
    case SrpOutcome::ReplayRejected:
      return "ReplayRejected";
    case SrpOutcome::ProtocolError:
      return "ProtocolError";
    case SrpOutcome::Timeout:
      return "Timeout";
    case SrpOutcome::ChannelClosed:
      return "ChannelClosed";
    case SrpOutcome::PinMismatch:
      return "PinMismatch";
    case SrpOutcome::ChainIncomplete:
      return "ChainIncomplete";
    // 三端共用这一个标记（Android 的 reason 里也写着 SRP_DOWNGRADE）：日志里要能一眼看出
    // 这次不是"码错了"、也不是"超时"，而是"对面在配对完成前先说了业务话"。
    case SrpOutcome::AuthDowngrade:
      return "SRP_DOWNGRADE";
  }
  return "Unknown";
}

// ---------------------------------------------------------------------------
// 服务端（宿主）
// ---------------------------------------------------------------------------

SrpHostHandshake::~SrpHostHandshake() { crypto::SrpFree(state_); }

Status SrpHostHandshake::Begin(std::string_view code) {
  if (state_ != nullptr || hello_seen_) {
    return Status::InvalidArgument;
  }
  // 口令 = 码的**规范形式**：宿主给 ABCD-1234、主控端给 abcd1234 时两边算出的 x 必须相同，
  // 所以规范化放在这里（握手层是"码→口令"的唯一翻译点），而不是各个调用点各做一次。
  const std::string normalized = NormalizePairCode(code);
  if (normalized.empty()) {
    return Status::InvalidArgument;
  }
  code_.assign(normalized);
  config_.username = kSrpUsername;
  config_.password = code_;
  config_.group = crypto::SrpGroup::Rfc5054_2048;
  config_.hash = crypto::SrpHash::Sha256;
  return crypto::SrpServerStart(config_, &server_hello_, &state_);
}

Status SrpHostHandshake::OnClientHello(const protocol::Hello& hello,
                                       protocol::AuthChallenge* challenge, bool* replayed) {
  if (replayed != nullptr) {
    *replayed = false;
  }
  if (challenge == nullptr || state_ == nullptr) {
    return Status::InvalidArgument;
  }
  if (hello.srp_client_A.empty() || hello.srp_client_A.size() > sizeof(client_A_)) {
    return Status::InvalidArgument;
  }
  if (hello.srp_nonce.size() != 8) {
    return Status::InvalidArgument;
  }
  const std::uint64_t nonce = LoadBigEndian64(hello.srp_nonce);
  if (nonce == 0) {
    return Status::InvalidArgument;
  }
  // 反重放闸门放在 SRP 运算之前：重复 nonce 不消耗盐/指数，也不泄露任何可用信息。
  // 先于 hello_seen_ 判定，才能把「同一次握手重放」与「第二次不同 nonce 的 hello」区分开。
  if (!AcceptClientNonce(nonce)) {
    if (replayed != nullptr) {
      *replayed = true;
    }
    return Status::InvalidArgument;
  }
  if (hello_seen_) {
    return Status::InvalidArgument;
  }
  std::memcpy(client_A_, hello.srp_client_A.data(), hello.srp_client_A.size());
  client_A_len_ = static_cast<std::uint16_t>(hello.srp_client_A.size());
  client_nonce_ = nonce;
  client_nonce_bytes_ = hello.srp_nonce;
  hello_seen_ = true;

  challenge->method = kSrpMethod;
  challenge->group = kSrpGroup;
  challenge->iterations = 0;
  challenge->salt.assign(server_hello_.salt, server_hello_.salt + sizeof(server_hello_.salt));
  challenge->server_B.assign(server_hello_.B, server_hello_.B + server_hello_.B_len);
  std::uint64_t challenge_nonce = 0;
  const Status nonce_status = RandomNonce(&challenge_nonce);
  if (!IsOk(nonce_status)) {
    return nonce_status;
  }
  StoreBigEndian64(challenge_nonce, &challenge->nonce);
  return Status::Ok;
}

Status SrpHostHandshake::OnAuthResponse(const protocol::AuthResponse& response, protocol::Start* start,
                                        bool* auth_ok) {
  if (auth_ok != nullptr) {
    *auth_ok = false;
  }
  if (start == nullptr || !hello_seen_ || state_ == nullptr) {
    return Status::InvalidArgument;
  }
  // M1 必须与同一次 hello 绑定，否则攻击者可以拿旧挑战里的证明来拼接。
  if (response.srp_nonce != client_nonce_bytes_) {
    return Status::InvalidArgument;
  }
  if (response.proof.size() != 32) {
    return Status::InvalidArgument;
  }

  std::uint8_t session_key[32] = {0};
  std::uint8_t proof_m2[32] = {0};
  bool matched = false;
  const ByteSpan client_A = MakeSpan(client_A_, client_A_len_);
  const Status status = crypto::SrpServerFinish(state_, client_A,
                                                MakeSpan(response.proof.data(), response.proof.size()),
                                                session_key, proof_m2, &matched);
  crypto::SrpFree(state_);
  state_ = nullptr;
  if (!IsOk(status)) {
    return status;
  }
  if (auth_ok != nullptr) {
    *auth_ok = matched;
  }
  if (!matched) {
    return Status::Ok;
  }

  start->session_id = "srp-" + std::to_string(client_nonce_);
  start->role = protocol::Role::Host;
  start->profile = protocol::ProfileId::Office;
  // schema_rev 7：主控端要靠这个位决定「锁定态要不要藏本地光标」。这里只转发采集后端的
  // 回答，不在会话层猜（猜错就是用户看不见光标）。
  start->cursor_baked = cursor_baked_;
  // schema_rev 10：屏表随 START 回报（主控端据此给出选屏入口）。空表 = 单屏，与缺省等价。
  start->displays = displays_;
  start->proof_m2.assign(proof_m2, proof_m2 + sizeof(proof_m2));
  return Status::Ok;
}

// ---------------------------------------------------------------------------
// 客户端（主控）
// ---------------------------------------------------------------------------

SrpClientHandshake::SrpClientHandshake(std::string_view code) : code_(NormalizePairCode(code)) {
  config_.username = kSrpUsername;
  config_.password = code_;
  config_.group = crypto::SrpGroup::Rfc5054_2048;
  config_.hash = crypto::SrpHash::Sha256;
}

SrpClientHandshake::~SrpClientHandshake() { crypto::SrpFree(state_); }

Status SrpClientHandshake::Begin(protocol::Hello* hello) {
  if (code_.empty() || hello == nullptr || state_ != nullptr) {
    return Status::InvalidArgument;
  }
  Status status = RandomNonce(&nonce_);
  if (!IsOk(status)) {
    return status;
  }
  status = crypto::SrpClientStart(config_, &client_hello_, &state_);
  if (!IsOk(status)) {
    state_ = nullptr;
    return status;
  }
  hello->version = protocol::kProtocolVersion;
  hello->platform = protocol::Platform::Windows;
  hello->device_id = "nycdesk-client";
  StoreBigEndian64(nonce_, &hello->srp_nonce);
  hello->srp_client_A.assign(client_hello_.A, client_hello_.A + client_hello_.A_len);
  return Status::Ok;
}

Status SrpClientHandshake::OnAuthChallenge(const protocol::AuthChallenge& challenge,
                                           protocol::AuthResponse* response) {
  if (response == nullptr || state_ == nullptr) {
    return Status::InvalidArgument;
  }
  if (challenge.method != kSrpMethod) {
    return Status::NotSupported;
  }
  if (!challenge.group.empty() && challenge.group != kSrpGroup) {
    return Status::NotSupported;
  }
  if (challenge.server_B.empty() || challenge.salt.empty()) {
    return Status::InvalidArgument;
  }

  std::uint8_t session_key[32] = {0};
  std::uint8_t proof_m1[32] = {0};
  void* kept = nullptr;
  const Status status =
      crypto::SrpClientFinish(state_, MakeSpan(challenge.server_B.data(), challenge.server_B.size()),
                              MakeSpan(challenge.salt.data(), challenge.salt.size()), session_key, proof_m1,
                              &kept);
  state_ = kept;
  if (!IsOk(status)) {
    return status;
  }
  response->device_id = "nycdesk-client";
  response->version = protocol::kProtocolVersion;
  response->proof.assign(proof_m1, proof_m1 + sizeof(proof_m1));
  StoreBigEndian64(nonce_, &response->srp_nonce);
  return Status::Ok;
}

Status SrpClientHandshake::OnStart(const protocol::Start& start, bool* auth_ok) {
  if (auth_ok != nullptr) {
    *auth_ok = false;
  }
  if (state_ == nullptr || start.proof_m2.size() != 32) {
    return Status::InvalidArgument;
  }
  bool matched = false;
  const Status status =
      crypto::SrpClientVerifyServer(state_, MakeSpan(start.proof_m2.data(), start.proof_m2.size()), &matched);
  crypto::SrpFree(state_);
  state_ = nullptr;
  if (!IsOk(status)) {
    return status;
  }
  if (auth_ok != nullptr) {
    *auth_ok = matched;
  }
  return Status::Ok;
}

// ---------------------------------------------------------------------------
// 通道编排
// ---------------------------------------------------------------------------

SrpOutcome RunHostHandshake(transport::Channel& channel, Clock& clock, std::string_view code,
                            std::uint32_t timeout_ms, std::string* client_device_id,
                            bool cursor_baked, std::vector<protocol::Display> displays,
                            bool* client_spoke) {
  const std::uint64_t deadline_ms = NowMs(clock) + timeout_ms;
  SrpHostHandshake handshake;
  handshake.SetCursorBaked(cursor_baked);
  handshake.SetDisplays(std::move(displays));
  if (!IsOk(handshake.Begin(code))) {
    return SrpOutcome::ProtocolError;
  }

  bool challenge_sent = false;
  std::vector<std::uint8_t> incoming;
  protocol::Hello hello{};
  while (NowMs(clock) <= deadline_ms) {
    (void)channel.Tick(NowMs(clock));
    const Status polled = channel.PollMessage(&incoming);
    if (polled == Status::NotFound) {
      if (channel.state() == transport::ChannelState::Closed) {
        return SrpOutcome::ChannelClosed;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;
    }
    if (!IsOk(polled)) {
      return SrpOutcome::ChannelClosed;
    }
    if (client_spoke != nullptr) {
      *client_spoke = true;  // 对端确实说话了：之后的断链是「握手没谈完」，不是"没来谈"
    }
    const std::string_view body(reinterpret_cast<const char*>(incoming.data()), incoming.size());

    if (!challenge_sent) {
      if (!HasField(body, "srp_client_A")) {
        continue;  // 非 SRP 消息：丢弃，继续等握手
      }
      if (!protocol::DecodeHello(body, &hello)) {
        return SrpOutcome::ProtocolError;
      }
      bool replayed = false;
      protocol::AuthChallenge challenge{};
      const Status status = handshake.OnClientHello(hello, &challenge, &replayed);
      if (replayed) {
        return SrpOutcome::ReplayRejected;
      }
      if (!IsOk(status)) {
        return SrpOutcome::ProtocolError;
      }
      const Status sent = SendBody(channel, clock, protocol::EncodeAuthChallenge(challenge), deadline_ms);
      if (!IsOk(sent)) {
        return OutcomeFromSend(sent);
      }
      challenge_sent = true;
      continue;
    }

    if (!HasField(body, "proof")) {
      continue;
    }
    protocol::AuthResponse response{};
    if (!protocol::DecodeAuthResponse(body, &response)) {
      return SrpOutcome::ProtocolError;
    }
    bool auth_ok = false;
    protocol::Start start{};
    const Status status = handshake.OnAuthResponse(response, &start, &auth_ok);
    if (!IsOk(status)) {
      return SrpOutcome::ProtocolError;
    }
    if (!auth_ok) {
      protocol::Error error{};
      error.code = "AUTH_FAILED";
      error.message = "配对码不匹配";
      error.fatal = true;
      (void)SendBody(channel, clock, protocol::EncodeError(error), deadline_ms);
      FlushBriefly(channel, clock, 100);
      return SrpOutcome::AuthFailed;
    }
    const Status sent = SendBody(channel, clock, protocol::EncodeStart(start), deadline_ms);
    if (!IsOk(sent)) {
      return OutcomeFromSend(sent);
    }
    if (client_device_id != nullptr) {
      *client_device_id = hello.device_id;
    }
    return SrpOutcome::Ok;
  }
  return SrpOutcome::Timeout;
}

SrpOutcome RunClientHandshake(transport::Channel& channel, Clock& clock, std::string_view code,
                              std::uint32_t timeout_ms) {
  const std::uint64_t deadline_ms = NowMs(clock) + timeout_ms;
  while (channel.state() != transport::ChannelState::Open) {
    const Status ticked = channel.Tick(NowMs(clock));
    if (ticked == Status::PinMismatch) {
      // 身份不符时重连没有意义：channel 的退避会一直重试到 SRP 预算耗尽，
      // 用户最后看到的是"配对超时"，而真实原因是证书/pin。
      std::fprintf(stderr, "srp: 建链时对端证书 SPKI pin 不匹配（TLS_PIN_MISMATCH）\n");
      return SrpOutcome::PinMismatch;
    }
    if (ticked == Status::ChainIncomplete) {
      // 同一条纪律：链不完整也是终态。让它进重试循环，最终会被洗成"配对超时"。
      std::fprintf(stderr, "srp: 建链时对端证书链不完整（TLS_CHAIN_INCOMPLETE）\n");
      return SrpOutcome::ChainIncomplete;
    }
    if (channel.state() == transport::ChannelState::Closed) {
      return SrpOutcome::ChannelClosed;
    }
    if (NowMs(clock) > deadline_ms) {
      return SrpOutcome::Timeout;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  SrpClientHandshake handshake(code);
  protocol::Hello hello{};
  if (!IsOk(handshake.Begin(&hello))) {
    return SrpOutcome::ProtocolError;
  }
  const Status hello_sent = SendBody(channel, clock, protocol::EncodeHello(hello), deadline_ms);
  if (!IsOk(hello_sent)) {
    return OutcomeFromSend(hello_sent);
  }

  bool proof_sent = false;
  std::vector<std::uint8_t> incoming;
  while (NowMs(clock) <= deadline_ms) {
    const Status ticked = channel.Tick(NowMs(clock));
    if (ticked == Status::PinMismatch) {
      return SrpOutcome::PinMismatch;
    }
    if (ticked == Status::ChainIncomplete) {
      return SrpOutcome::ChainIncomplete;
    }
    const Status polled = channel.PollMessage(&incoming);
    if (polled == Status::NotFound) {
      if (channel.state() == transport::ChannelState::Closed) {
        return SrpOutcome::ChannelClosed;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;
    }
    if (!IsOk(polled)) {
      return SrpOutcome::ChannelClosed;
    }
    const std::string_view body(reinterpret_cast<const char*>(incoming.data()), incoming.size());

    if (!proof_sent) {
      if (!HasField(body, "server_B")) {
        // 还没收到挑战就先来了业务消息（视频/统计/输入回声）：对面不是那台在等配对的被控端。
        //
        // 这条以前返回 NotRequired（"对端没开 --require-code，放行"），而那正好是 R-12 的洞：
        // 无 pin 时身份只剩 SRP，中间人抢先回一帧任意 JSON 就让本端跳过认证。没码的会话根本
        // 不进这里（SrpRequired），所以这里只可能是"应该有挑战却没有"。判据仍然是
        // "对端已经在说业务话"——要求配对的宿主在认证通过前一条业务消息都不会发。
        return SrpOutcome::AuthDowngrade;
      }
      protocol::AuthChallenge challenge{};
      if (!protocol::DecodeAuthChallenge(body, &challenge)) {
        return SrpOutcome::ProtocolError;
      }
      protocol::AuthResponse response{};
      if (!IsOk(handshake.OnAuthChallenge(challenge, &response))) {
        return SrpOutcome::ProtocolError;
      }
      const Status sent = SendBody(channel, clock, protocol::EncodeAuthResponse(response), deadline_ms);
      if (!IsOk(sent)) {
        return OutcomeFromSend(sent);
      }
      proof_sent = true;
      continue;
    }

    if (HasField(body, "proof_m2")) {
      protocol::Start start{};
      if (!protocol::DecodeStart(body, &start)) {
        return SrpOutcome::ProtocolError;
      }
      bool auth_ok = false;
      if (!IsOk(handshake.OnStart(start, &auth_ok))) {
        return SrpOutcome::ProtocolError;
      }
      return auth_ok ? SrpOutcome::Ok : SrpOutcome::AuthFailed;
    }
    if (HasField(body, "code")) {
      protocol::Error error{};
      if (protocol::DecodeError(body, &error) && error.code == "AUTH_FAILED") {
        return SrpOutcome::AuthFailed;
      }
      return SrpOutcome::ProtocolError;
    }
  }
  return SrpOutcome::Timeout;
}

Status FailHandshake(transport::Channel& channel, SrpOutcome outcome, const char* role,
                     std::string_view transport, log::EventSink& event_sink) {
  const char* code = SrpFailureCode(outcome);
  std::printf("srp_failed code=%s reason=%s\n", code, SrpOutcomeName(outcome));
  std::fflush(stdout);

  log::Event failed("auth.failed");
  // transport 由调用方按**这条链路实际的**传输报：这里原先写死 "tcp"，于是 TLS 会话配对
  // 失败时审计日志说传输是明文——排障时会去查一个根本不存在的重传/防火墙问题。
  failed.Role(role).Transport(transport).ErrorCode(code);
  event_sink.Write(failed);

  // 认证没过就必须立刻断链：绝不能让未认证的对端停留在「可以发业务消息」的状态。
  channel.Close();
  return outcome == SrpOutcome::Timeout ? Status::Timeout : Status::Internal;
}

}  // namespace session
}  // namespace nycdesk
