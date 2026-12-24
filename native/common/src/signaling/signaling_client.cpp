#include "nycdesk/signaling/signaling_client.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>

#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/transport/tls.hpp"

namespace nycdesk {
namespace signaling {
namespace {

// Envelope 是本文件唯一手写的 wire 细节：id 是数字，body 是生成代码产出的 JSON 对象。
// seq 是请求序号（NYCD-350 F-14）：服务端原样回显，用来丢弃前一次超时请求的迟到回复；
// seq == 0 时不写该键（推送/老调用点保持原字节形态）。
std::string MakeEnvelope(protocol::MsgID id, const std::string& body, std::uint64_t seq = 0) {
  std::string out = "{\"id\":" + std::to_string(static_cast<unsigned>(id));
  if (seq != 0) {
    out += ",\"seq\":" + std::to_string(seq);
  }
  out += ",\"body\":" + body + "}\n";
  return out;
}

Status DecodeReply(std::string_view body, std::string* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = std::string(body);
  return Status::Ok;
}

}  // namespace

Client::~Client() { Close(); }

Status Client::Dial(const DialOptions& options) {
  Close();
  if (options.host == nullptr || options.port == 0) {
    return Status::InvalidArgument;
  }
  transport::Endpoint endpoint{};
  // 不用 strncpy：MSVC /WX 把 C4996 当错误，strncpy_s 又是 MSVC 私有扩展（MinGW 没有）。
  const std::size_t host_length = std::strlen(options.host);
  const std::size_t copy_length = host_length < sizeof(endpoint.host) - 1 ? host_length : sizeof(endpoint.host) - 1;
  std::memcpy(endpoint.host, options.host, copy_length);
  endpoint.host[copy_length] = '\0';
  endpoint.port = options.port;
  transport::Socket* socket = nullptr;
  std::string negotiated;
  // 信令服务器钉**中间 CA**（D-053）：叶子每 90 天换新私钥，钉叶子等于每次续期都要
  // 给每台客户端推配置；钉中间 CA 之后续期对客户端零动作。对端没带中间证书时
  // DialTls 返回 ChainIncomplete（不退回校验叶子）。
  const Status status = transport::DialTls(endpoint, options.spki_pin_sha256_hex, options.timeout_ms, &socket,
                                           &negotiated, transport::PeerPinSubject::kIssuerCA);
  if (!IsOk(status) || socket == nullptr) {
    return IsOk(status) ? Status::IoError : status;
  }
  (void)socket->SetTimeout(5000, 30000);
  {
    // 运行期重连（2026-12-02 P0）让 Dial 不再只在启动路径上被调用一次：心跳线程重建
    // 连接时，主线程可能正等着中继授权。socket_ 的替换必须在锁内完成，否则另一侧
    // 可能读到被替换掉的指针（写 half-open socket 是 UB，不是"偶尔失败"）。
    std::lock_guard<std::mutex> guard(mu_);
    socket_.reset(socket);
    rx_.clear();
    last_error_ = protocol::SignalingError{};
    tls_version_ = std::move(negotiated);
    // 新连接不是"坏的"：Close() 会把 pump_broken_ 置真，这里必须清掉，否则
    // Dial 之后、StartPushPump 之前等待口会被误判成 IoError 而不是 Busy。
    pump_broken_ = false;
    relay_pending_ = false;
    relay_error_ = false;
    reply_ready_ = false;
    reply_is_error_ = false;
  }
  return Status::Ok;
}

void Client::Close() {
  {
    std::lock_guard<std::mutex> guard(mu_);
    pump_stop_ = true;
  }
  // 先唤醒所有等回复的调用方，再等泵退出：泵阻塞在 Recv 上最多一个轮询节拍
  // （StartPushPump 把 recv 超时压到 250ms），所以 join 不会拖住退出路径。
  cv_.notify_all();
  if (pump_.joinable()) {
    pump_.join();
  }
  std::lock_guard<std::mutex> guard(mu_);
  if (socket_ != nullptr) {
    socket_->Close();
    socket_.reset();
  }
  rx_.clear();
  pump_active_ = false;
  pump_broken_ = true;
  reply_pending_ = false;
  relay_pending_ = false;
  relay_error_ = false;
  grants_.clear();
  punch_offers_.clear();
}

Status Client::StartPushPump() {
  std::lock_guard<std::mutex> guard(mu_);
  if (socket_ == nullptr) {
    return Status::IoError;
  }
  if (pump_active_) {
    return Status::Ok;
  }
  // 泵断链退出后 pump_active_ 会被清掉（见 PumpLoop 末尾）：重连路径再次 StartPushPump
  // 时必须先回收旧线程，否则给 joinable 的 std::thread 赋值会直接 std::terminate。
  if (pump_.joinable()) {
    pump_.join();
  }
  // 泵是唯一读者：recv 超时同时是"轮询节拍"和"Close 的最长等待"。
  // 250ms 足够让心跳/授权的到达延迟不可感知，又不会让退出卡住。
  (void)socket_->SetTimeout(250, 30000);
  pump_stop_ = false;
  pump_broken_ = false;
  pump_active_ = true;
  pump_ = std::thread([this] { PumpLoop(); });
  return Status::Ok;
}

void Client::PumpLoop() {
  std::string buffer;  // 泵私有：rx_ 留给非泵路径，避免两处共享缓冲
  for (;;) {
    const std::size_t newline = buffer.find('\n');
    if (newline != std::string::npos) {
      std::string line = buffer.substr(0, newline);
      buffer.erase(0, newline + 1);
      Dispatch(line);
      continue;
    }
    {
      std::lock_guard<std::mutex> guard(mu_);
      if (pump_stop_) {
        return;
      }
    }
    if (socket_ == nullptr) {
      break;
    }
    char chunk[4096];
    std::size_t got = 0;
    const Status status = socket_->Recv(chunk, sizeof(chunk), &got);
    if (status == Status::Timeout) {
      continue;
    }
    if (!IsOk(status)) {
      break;
    }
    buffer.append(chunk, got);
    if (buffer.size() > (1u << 20)) {
      break;  // 一行超过 1 MiB：对面不是信令服务
    }
  }
  std::lock_guard<std::mutex> guard(mu_);
  pump_active_ = false;  // 泵线程已经退出：后续重试路径不能误判"泵还活着"
  pump_broken_ = true;
  cv_.notify_all();
}

void Client::Dispatch(std::string_view line) {
  json::Value envelope_value;
  if (!IsOk(json::Parse(line, &envelope_value)) || !envelope_value.IsObject()) {
    return;
  }
  const json::Value* id_value = envelope_value.Find("id");
  std::uint64_t id_number = 0;
  if (id_value == nullptr || !id_value->AsU64(&id_number)) {
    return;
  }
  const json::Value* body_value = envelope_value.Find("body");
  if (body_value == nullptr) {
    return;
  }
  const std::string body_text = json::Write(*body_value);
  const auto received_id = static_cast<protocol::MsgID>(id_number);
  std::uint64_t reply_seq = 0;
  if (const json::Value* seq_value = envelope_value.Find("seq"); seq_value != nullptr) {
    (void)seq_value->AsU64(&reply_seq);
  }

  std::lock_guard<std::mutex> guard(mu_);
  if (received_id == protocol::MsgID::SignalingError) {
    // 迟到的错误回复同样按 seq 丢弃（NYCD-350 F-14）：RoundTrip 的请求带非零 seq，
    // 服务端回显；对不上当前等待的请求就丢掉，不能命中新请求或中继等待。
    // seq == 0 是推送/中继申请（不带 seq）或老服务端，保持原行为。
    if (reply_seq != 0 && (!reply_pending_ || reply_seq != reply_seq_)) {
      std::fprintf(stderr, "signaling: 丢弃迟到错误回复 seq=%llu（期望 seq=%llu）\n",
                   static_cast<unsigned long long>(reply_seq),
                   static_cast<unsigned long long>(reply_seq_));
      return;
    }
    (void)protocol::DecodeSignalingError(body_text, &last_error_);
    std::fprintf(stderr, "signaling: server error code=%s message=%s\n", last_error_.code.c_str(),
                 last_error_.message.c_str());
    if (reply_pending_) {
      reply_ready_ = true;
      reply_is_error_ = true;
    }
    // 服务端拒绝中继申请（RELAY_REQUIRED 等）回的是 SignalingError，不是 105 推送：
    // 不唤醒 RequestRelay 的话它会空等满 relay_wait_ms（默认 6 秒）才回落直连
    // （NYCD-350 F-02）。中继申请不带 seq（回显 0），带非零 seq 的错误属于某次 RPC。
    if (relay_pending_ && reply_seq == 0) {
      relay_error_ = true;
    }
    cv_.notify_all();
    return;
  }
  if (received_id == protocol::MsgID::SignalingRelay) {
    protocol::SignalingRelay grant{};
    if (protocol::DecodeSignalingRelay(body_text, &grant)) {
      grants_.push_back(std::move(grant));
      cv_.notify_all();
    }
    return;
  }
  if (received_id == protocol::MsgID::SignalingPunchOffer) {
    // 转推过来的对端端点：与 relay 授权同一条理由排队等 Wait*，不让它和 RPC 回复抢那条连接。
    protocol::SignalingPunchOffer offer{};
    if (protocol::DecodeSignalingPunchOffer(body_text, &offer)) {
      punch_offers_.push_back(std::move(offer));
      cv_.notify_all();
    }
    return;
  }
  if (reply_pending_ && received_id == reply_id_) {
    // 前一次同 id 请求超时后迟到的回复不能当成这次请求的回复（NYCD-350 F-14）：
    // 新服务端回显请求序号，对不上就丢弃继续等；老服务端不回显（seq=0）时退回按 id 匹配。
    if (reply_seq != 0 && reply_seq != reply_seq_) {
      std::fprintf(stderr, "signaling: 丢弃迟到回复 id=%llu seq=%llu（期望 seq=%llu）\n",
                   static_cast<unsigned long long>(id_number),
                   static_cast<unsigned long long>(reply_seq),
                   static_cast<unsigned long long>(reply_seq_));
      return;
    }
    reply_body_ = body_text;
    reply_ready_ = true;
    reply_is_error_ = false;
    cv_.notify_all();
    return;
  }
  // 泵模式下"看不懂的 id"不能直接判失败：推送与回复共用这条连接，而推送的种类会
  // 随 schema 演进增加。丢掉并留一行日志，比让整条信令连接假死好。
  std::fprintf(stderr, "signaling: 丢弃未知入站消息 id=%llu\n", static_cast<unsigned long long>(id_number));
}

bool Client::WaitForReplyLocked(std::unique_lock<std::mutex>& lock, std::uint32_t timeout_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (!reply_ready_ && !pump_broken_) {
    if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
      return false;
    }
  }
  return reply_ready_;
}

Status Client::RequestRelay(const protocol::SignalingRelay& request, protocol::SignalingRelay* grant,
                            std::uint32_t timeout_ms) {
  if (grant == nullptr) {
    return Status::InvalidArgument;
  }
  std::unique_lock<std::mutex> lock(mu_);
  // 链路不在（首次 Dial 之前、或 LinkSupervisor 重连期间 Drop 之后）不是调用方参数错：
  // 用 Busy 表达"这一刻问不到，稍后重试"，与"参数非法"分开。以前这里返回
  // InvalidArgument，宿主每 200ms 把 (udp_skipped, relay_grant_skipped) 两条错误成对打进
  // 日志，看起来像打洞本身坏了（NYCD-164 现场 22 对）。
  if (socket_ == nullptr) {
    return Status::Busy;  // 没有泵就没有人能分发推送
  }
  if (!pump_active_) {
    return pump_broken_ ? Status::IoError : Status::Busy;
  }
  // 入口清掉上一次 RPC 的残留错误：服务端拒绝中继时 last_error_ 必须是**这一次**的
  // 错误码（session_bootstrap 靠它区分 RELAY_REQUIRED 与更早的身份登记失败）。
  last_error_ = protocol::SignalingError{};
  const std::string envelope =
      MakeEnvelope(protocol::MsgID::SignalingRelay, protocol::EncodeSignalingRelay(request));
  const Status wrote =
      socket_->Send(MakeSpan(reinterpret_cast<const std::uint8_t*>(envelope.data()), envelope.size()));
  if (!IsOk(wrote)) {
    return wrote;
  }
  const std::uint32_t budget = timeout_ms == 0 ? rpc_timeout_ms_ : timeout_ms;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budget);
  relay_pending_ = true;
  relay_error_ = false;
  while (grants_.empty()) {
    if (pump_broken_) {
      relay_pending_ = false;
      return Status::IoError;
    }
    if (relay_error_) {
      relay_pending_ = false;
      return Status::Internal;  // 错误码在 last_error()，由调用方分类
    }
    if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
      relay_pending_ = false;
      return Status::Timeout;
    }
  }
  relay_pending_ = false;
  *grant = grants_.front();
  grants_.pop_front();
  return Status::Ok;
}

Status Client::WaitRelayGrant(protocol::SignalingRelay* grant, std::uint32_t timeout_ms) {
  if (grant == nullptr) {
    return Status::InvalidArgument;
  }
  std::unique_lock<std::mutex> lock(mu_);
  if (socket_ == nullptr) {
    return Status::Busy;  // 链路重连中：稍后重试，不是调用方参数错（见 RequestRelay 同一理由）
  }
  if (!pump_active_) {
    return pump_broken_ ? Status::IoError : Status::Busy;
  }
  const std::uint32_t budget = timeout_ms == 0 ? rpc_timeout_ms_ : timeout_ms;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budget);
  while (grants_.empty()) {
    if (pump_broken_) {
      return Status::IoError;
    }
    if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
      return Status::Timeout;
    }
  }
  *grant = grants_.front();
  grants_.pop_front();
  return Status::Ok;
}

Status Client::SubmitPunch(const protocol::SignalingPunchOffer& request,
                            protocol::SignalingPunchReply* reply, std::uint32_t timeout_ms) {
  if (reply == nullptr) {
    return Status::InvalidArgument;
  }
  std::string reply_body;
  const Status status =
      RoundTrip(protocol::MsgID::SignalingPunchOffer, protocol::EncodeSignalingPunchOffer(request),
                protocol::MsgID::SignalingPunchReply, &reply_body, timeout_ms);
  if (status == Status::Timeout) {
    return status;
  }
  if (!IsOk(status)) {
    return status;
  }
  return protocol::DecodeSignalingPunchReply(reply_body, reply) ? Status::Ok : Status::Internal;
}

Status Client::WaitPunchOffer(protocol::SignalingPunchOffer* offer, std::uint32_t timeout_ms) {
  if (offer == nullptr) {
    return Status::InvalidArgument;
  }
  std::unique_lock<std::mutex> lock(mu_);
  if (socket_ == nullptr) {
    return Status::Busy;  // 链路重连中：这一刻没有转推通道，稍后重试
  }
  if (!pump_active_) {
    return pump_broken_ ? Status::IoError : Status::Busy;
  }
  const std::uint32_t budget = timeout_ms == 0 ? rpc_timeout_ms_ : timeout_ms;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budget);
  while (punch_offers_.empty()) {
    if (pump_broken_) {
      return Status::IoError;
    }
    if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
      return Status::Timeout;
    }
  }
  *offer = punch_offers_.front();
  punch_offers_.pop_front();
  return Status::Ok;
}

Status Client::WriteAll(std::string_view text) {
  if (socket_ == nullptr) {
    return Status::IoError;
  }
  return socket_->Send(MakeSpan(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

Status Client::ReadLine(std::string* line) {
  if (line == nullptr) {
    return Status::InvalidArgument;
  }
  line->clear();
  for (;;) {
    const std::size_t newline = rx_.find('\n');
    if (newline != std::string::npos) {
      *line = rx_.substr(0, newline);
      rx_.erase(0, newline + 1);
      return Status::Ok;
    }
    if (rx_.size() > (1u << 20)) {
      return Status::Internal;
    }
    char chunk[4096];
    std::size_t got = 0;
    const Status status = socket_->Recv(chunk, sizeof(chunk), &got);
    if (status == Status::Timeout) {
      return Status::Timeout;
    }
    if (!IsOk(status)) {
      return status;
    }
    rx_.append(chunk, got);
  }
}

Status Client::RoundTrip(protocol::MsgID request_id, const std::string& body, protocol::MsgID reply_id,
                         std::string* reply_body, std::uint32_t timeout_ms) {
  // unique_lock 而不是 lock_guard：泵模式下这里要在这把锁上等条件变量。
  std::unique_lock<std::mutex> guard(mu_);
  if (socket_ == nullptr) {
    return Status::IoError;
  }
  last_error_ = protocol::SignalingError{};
  const std::uint64_t request_seq = next_request_seq_++;
  const std::string envelope = MakeEnvelope(request_id, body, request_seq);
  Status status = WriteAll(envelope);
  if (!IsOk(status)) {
    return status;
  }

  if (pump_active_) {
    // 泵模式：回复由泵分发回来。这里只等，不再自己读 —— 两个读者会把同一行拆成两半。
    reply_pending_ = true;
    reply_ready_ = false;
    reply_is_error_ = false;
    reply_id_ = reply_id;
    reply_seq_ = request_seq;
    reply_body_.clear();
    const bool ready = WaitForReplyLocked(guard, timeout_ms == 0 ? rpc_timeout_ms_ : timeout_ms);
    reply_pending_ = false;
    if (!ready) {
      return pump_broken_ ? Status::IoError : Status::Timeout;
    }
    if (reply_is_error_) {
      return Status::Internal;
    }
    return DecodeReply(reply_body_, reply_body);
  }


  // 一条 RPC = 一行回复。信令服务在本连接上不会主动推送消息（relay 也走请求-回复语义）。
  std::string line;
  for (int attempt = 0; attempt < 4; ++attempt) {
    status = ReadLine(&line);
    if (!IsOk(status)) {
      return status;
    }
    json::Value envelope_value;
    if (!IsOk(json::Parse(line, &envelope_value)) || !envelope_value.IsObject()) {
      continue;
    }
    const json::Value* id_value = envelope_value.Find("id");
    std::uint64_t id_number = 0;
    if (id_value == nullptr || !id_value->AsU64(&id_number)) {
      continue;
    }
    const json::Value* body_value = envelope_value.Find("body");
    if (body_value == nullptr) {
      continue;
    }
    const std::string body_text = json::Write(*body_value);
    const auto received_id = static_cast<protocol::MsgID>(id_number);
    std::uint64_t reply_seq = 0;
    if (const json::Value* seq_value = envelope_value.Find("seq"); seq_value != nullptr) {
      (void)seq_value->AsU64(&reply_seq);
    }
    const bool stale_seq = reply_seq != 0 && reply_seq != request_seq;
    if (received_id == protocol::MsgID::SignalingError) {
      if (stale_seq) {
        continue;  // 前一次超时请求的迟到错误回复：跳过，继续读本次的回复
      }
      (void)protocol::DecodeSignalingError(body_text, &last_error_);
      std::fprintf(stderr, "signaling: server error code=%s message=%s\n", last_error_.code.c_str(),
                   last_error_.message.c_str());
      return Status::Internal;
    }
    if (received_id != reply_id) {
      // 乱序/串包不是"跳过就好"：继续读会掩盖会话状态错乱，直接失败。
      std::fprintf(stderr, "signaling: 期望 id=%u，收到 id=%llu\n", static_cast<unsigned>(reply_id),
                   static_cast<unsigned long long>(id_number));
      return Status::Internal;
    }
    if (stale_seq) {
      continue;  // 前一次超时请求的迟到回复：跳过，继续读本次的回复
    }
    return DecodeReply(body_text, reply_body);
  }
  return Status::Internal;
}

Status Client::Register(const protocol::SignalingRegister& request, protocol::SignalingRegisterReply* reply) {
  if (reply == nullptr) {
    return Status::InvalidArgument;
  }
  std::string body;
  const Status status = RoundTrip(protocol::MsgID::SignalingRegister, protocol::EncodeSignalingRegister(request),
                                  protocol::MsgID::SignalingRegisterReply, &body);
  if (!IsOk(status)) {
    return status;
  }
  if (!protocol::DecodeSignalingRegisterReply(body, reply)) {
    return Status::InvalidArgument;
  }
  return Status::Ok;
}

Status Client::Lookup(const protocol::SignalingLookup& request, protocol::SignalingLookupReply* reply) {
  if (reply == nullptr) {
    return Status::InvalidArgument;
  }
  std::string body;
  const Status status = RoundTrip(protocol::MsgID::SignalingLookup, protocol::EncodeSignalingLookup(request),
                                  protocol::MsgID::SignalingLookupReply, &body);
  if (!IsOk(status)) {
    return status;
  }
  if (!protocol::DecodeSignalingLookupReply(body, reply)) {
    return Status::InvalidArgument;
  }
  return Status::Ok;
}

Status Client::Connect(const protocol::SignalingConnect& request, protocol::SignalingConnectReply* reply) {
  if (reply == nullptr) {
    return Status::InvalidArgument;
  }
  std::string body;
  const Status status = RoundTrip(protocol::MsgID::SignalingConnect, protocol::EncodeSignalingConnect(request),
                                  protocol::MsgID::SignalingConnectReply, &body);
  if (!IsOk(status)) {
    return status;
  }
  if (!protocol::DecodeSignalingConnectReply(body, reply)) {
    return Status::InvalidArgument;
  }
  return Status::Ok;
}

Status Client::SendCandidate(const protocol::SignalingCandidate& request,
                             protocol::SignalingCandidateReply* reply) {
  if (reply == nullptr) {
    return Status::InvalidArgument;
  }
  std::string body;
  const Status status = RoundTrip(protocol::MsgID::SignalingCandidate, protocol::EncodeSignalingCandidate(request),
                                  protocol::MsgID::SignalingCandidateReply, &body);
  if (!IsOk(status)) {
    return status;
  }
  if (!protocol::DecodeSignalingCandidateReply(body, reply)) {
    return Status::InvalidArgument;
  }
  return Status::Ok;
}

Status Client::Ping(std::uint64_t nonce, protocol::SignalingPingReply* reply) {
  if (reply == nullptr) {
    return Status::InvalidArgument;
  }
  protocol::SignalingPing request{};
  request.nonce = nonce;
  std::string body;
  const Status status = RoundTrip(protocol::MsgID::SignalingPing, protocol::EncodeSignalingPing(request),
                                  protocol::MsgID::SignalingPingReply, &body);
  if (!IsOk(status)) {
    return status;
  }
  if (!protocol::DecodeSignalingPingReply(body, reply)) {
    return Status::InvalidArgument;
  }
  return Status::Ok;
}

}  // namespace signaling
}  // namespace nycdesk
