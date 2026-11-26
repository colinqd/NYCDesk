#include "nycdesk/signaling/signaling_client.hpp"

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
std::string MakeEnvelope(protocol::MsgID id, const std::string& body) {
  return "{\"id\":" + std::to_string(static_cast<unsigned>(id)) + ",\"body\":" + body + "}\n";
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
  tls_version_.clear();
  // 信令服务器钉**中间 CA**（D-053）：叶子每 90 天换新私钥，钉叶子等于每次续期都要
  // 给每台客户端推配置；钉中间 CA 之后续期对客户端零动作。对端没带中间证书时
  // DialTls 返回 ChainIncomplete（不退回校验叶子）。
  const Status status = transport::DialTls(endpoint, options.spki_pin_sha256_hex, options.timeout_ms, &socket,
                                           &tls_version_, transport::PeerPinSubject::kIssuerCA);
  if (!IsOk(status) || socket == nullptr) {
    return IsOk(status) ? Status::IoError : status;
  }
  (void)socket->SetTimeout(5000, 30000);
  socket_.reset(socket);
  rx_.clear();
  last_error_ = protocol::SignalingError{};
  return Status::Ok;
}

void Client::Close() {
  std::lock_guard<std::mutex> guard(mu_);
  if (socket_ != nullptr) {
    socket_->Close();
    socket_.reset();
  }
  rx_.clear();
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
                         std::string* reply_body) {
  std::lock_guard<std::mutex> guard(mu_);
  if (socket_ == nullptr) {
    return Status::IoError;
  }
  last_error_ = protocol::SignalingError{};
  const std::string envelope = MakeEnvelope(request_id, body);
  Status status = WriteAll(envelope);
  if (!IsOk(status)) {
    return status;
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
    if (received_id == protocol::MsgID::SignalingError) {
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
