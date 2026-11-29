// 宿主侧客户端与服务端请求处理器（纯逻辑）。

#include "nycdesk/unlock/client.hpp"

#include <utility>

namespace nycdesk {
namespace unlock {
namespace {

Kind ResponseKindFor(Kind kind) {
  switch (kind) {
    case Kind::InjectKey:
      return Kind::KeyAck;
    case Kind::InjectMouse:
      return Kind::MouseAck;
    case Kind::Unlock:
      return Kind::UnlockAck;
    default:
      return Kind::Pong;
  }
}

AckStatus AckFor(UnlockOutcome outcome) {
  switch (outcome) {
    case UnlockOutcome::Ok:
      return AckStatus::Ok;
    case UnlockOutcome::WrongPassword:
      return AckStatus::WrongPassword;
    case UnlockOutcome::NotLocked:
      return AckStatus::NotLocked;
    case UnlockOutcome::Unavailable:
      return AckStatus::Unavailable;
    default:
      return AckStatus::Internal;
  }
}

// 口令在 Request 里的生命周期由这一小段守卫兜住：无论是正常返回、早退还是异常路径，
// 离开作用域都会清零。手写在不同分支里清，漏一条就是一个长期驻留的秘密。
class PasswordGuard {
 public:
  explicit PasswordGuard(std::string* value) : value_(value) {}
  ~PasswordGuard() { ZeroizeString(value_); }
  PasswordGuard(const PasswordGuard&) = delete;
  PasswordGuard& operator=(const PasswordGuard&) = delete;

 private:
  std::string* value_;
};

AckStatus AckFor(Status status) {
  switch (status) {
    case Status::Ok:
      return AckStatus::Ok;
    case Status::NotSupported:
      return AckStatus::UnsupportedDesktop;
    case Status::NotFound:
      return AckStatus::UnsupportedDesktop;
    case Status::InvalidArgument:
      return AckStatus::BadRequest;
    default:
      return AckStatus::InjectFailed;
  }
}

bool WriteResponse(std::vector<std::uint8_t>* response, const HmacKey& key, Kind kind,
                   std::uint64_t seq, AckStatus status, std::string detail) {
  if (detail.size() > kMaxDetailBytes) {
    detail.resize(kMaxDetailBytes);
  }
  Response reply;
  reply.kind = kind;
  reply.seq = seq;
  reply.status = status;
  reply.detail = std::move(detail);
  return EncodeResponse(key, reply, response) == Status::Ok;
}

}  // namespace

UnlockClient::UnlockClient(PipeTransport* transport, const HmacKey& key)
    : transport_(transport), key_(key) {}

ClientResult UnlockClient::Send(const Request& request, Kind expected_response,
                                std::uint32_t timeout_ms) {
  ClientResult result;
  if (transport_ == nullptr) {
    result.outcome = ClientOutcome::BadResponse;
    result.detail = "没有传输层";
    return result;
  }
  std::vector<std::uint8_t> frame;
  if (EncodeRequest(key_, request, &frame) != Status::Ok) {
    result.outcome = ClientOutcome::BadResponse;
    result.status = Status::InvalidArgument;
    result.detail = "请求字段非法，未发送";
    return result;
  }
  const Status connected = transport_->Connect(timeout_ms);
  if (connected != Status::Ok) {
    // NotFound 才是「服务/会话不存在」；超时与 IO 故障是链路问题，两者都不该被当成
    // 认证失败，否则用户会看到「密钥不对」而实际只是服务没起。
    result.status = connected;
    result.outcome = connected == Status::NotFound ? ClientOutcome::ServiceUnavailable
                                                   : ClientOutcome::TransportError;
    result.detail = connected == Status::NotFound ? "助手服务不可达（未安装或未运行）"
                                                  : "助手服务连接失败";
    transport_->Close();
    return result;
  }
  std::vector<std::uint8_t> reply;
  const Status exchanged = transport_->Exchange(MakeSpan(frame.data(), frame.size()), &reply, timeout_ms);
  if (exchanged != Status::Ok) {
    result.status = exchanged;
    result.outcome = ClientOutcome::TransportError;
    result.detail = "请求未完成";
    transport_->Close();
    return result;
  }
  Response response;
  const Decoded decoded = DecodeResponse(key_, MakeSpan(reply.data(), reply.size()), &response);
  if (!decoded.ok()) {
    // 消息坏了或 MAC 不对：对端拿不出我们能验的响应，就等于身份没被确认。
    result.outcome = decoded.reject == Reject::BadMac ? ClientOutcome::AuthenticationFailed
                                                      : ClientOutcome::BadResponse;
    result.detail = decoded.reject == Reject::BadMac ? "响应校验失败（会话密钥不一致）"
                                                     : "响应格式非法";
    transport_->Close();
    return result;
  }
  if (response.kind != expected_response || response.seq != request.seq) {
    result.outcome = ClientOutcome::BadResponse;
    result.detail = "响应与请求不对应";
    transport_->Close();
    return result;
  }
  result.status = Status::Ok;
  result.ack = response.status;
  result.detail = response.detail;
  switch (response.status) {
    case AckStatus::Ok:
      result.outcome = ClientOutcome::Ok;
      break;
    case AckStatus::Unauthorized:
      // 身份类失败：不重试、不降级。宿主看到它必须停止这条通道。
      result.outcome = ClientOutcome::AuthenticationFailed;
      break;
    case AckStatus::Replay:
      result.outcome = ClientOutcome::Rejected;
      break;
    default:
      result.outcome = ClientOutcome::Rejected;
      break;
  }
  return result;
}

ClientResult UnlockClient::Ping(std::uint32_t timeout_ms) {
  Request request;
  request.kind = Kind::Ping;
  request.seq = ++seq_;
  return Send(request, Kind::Pong, timeout_ms);
}

ClientResult UnlockClient::InjectKey(const KeyEvent& event, std::uint32_t timeout_ms) {
  if (event.scan_code == 0) {
    ClientResult result;
    result.outcome = ClientOutcome::BadResponse;
    result.status = Status::InvalidArgument;
    result.detail = "scan_code 不能为 0";
    return result;
  }
  Request request;
  request.kind = Kind::InjectKey;
  request.seq = ++seq_;
  request.key = event;
  return Send(request, Kind::KeyAck, timeout_ms);
}

ClientResult UnlockClient::InjectMouse(const MouseEvent& event, std::uint32_t timeout_ms) {
  Request request;
  request.kind = Kind::InjectMouse;
  request.seq = ++seq_;
  request.mouse = event;
  return Send(request, Kind::MouseAck, timeout_ms);
}

ClientResult UnlockClient::Unlock(const std::string& password, std::uint32_t timeout_ms) {
  if (password.empty() || password.size() > kMaxPasswordBytes) {
    ClientResult result;
    result.outcome = ClientOutcome::BadResponse;
    result.status = Status::InvalidArgument;
    result.detail = password.empty() ? "口令为空" : "口令过长";
    return result;
  }
  Request request;
  request.kind = Kind::Unlock;
  request.seq = ++seq_;
  request.password = password;
  const ClientResult result = Send(request, Kind::UnlockAck, timeout_ms);
  ZeroizeString(&request.password);
  return result;
}

RequestHandler::RequestHandler(Sink* sink, const HmacKey& key) : sink_(sink), key_(key) {}

Status RequestHandler::Handle(ByteSpan frame, std::vector<std::uint8_t>* response) {
  Request request;
  const Decoded decoded = DecodeRequest(key_, frame, &request);
  if (!decoded.ok()) {
    // 解码失败一律断开且不回包：MAC 不对说明双方密钥不同（回包对方也验不过），
    // 其余解码失败说明帧边界已不可信（继续读只会把垃圾当消息）。
    if (decoded.reject == Reject::BadMac) {
      mac_failed_ = true;
    }
    ++rejected_;
    return Status::IoError;
  }
  if (!replay_.Accept(request.seq)) {
    ++rejected_;
    if (!WriteResponse(response, key_, ResponseKindFor(request.kind), request.seq, AckStatus::Replay,
                       "序号未递增")) {
      return Status::Internal;
    }
    return Status::Ok;
  }
  if (sink_ == nullptr) {
    ++rejected_;
    return WriteResponse(response, key_, ResponseKindFor(request.kind), request.seq,
                         AckStatus::Internal, "注入后端不可用")
               ? Status::Ok
               : Status::Internal;
  }
  // 从这一行起口令已经在手里了：守卫保证它在本函数任何出口都被清零。
  PasswordGuard password_guard(&request.password);
  std::string detail;
  Status outcome = Status::Ok;
  switch (request.kind) {
    case Kind::Ping:
      break;
    case Kind::Unlock: {
      ++unlock_attempts_;
      // 口令**不进入 detail**：那条字符串会被写回对端并进日志，口令进去就等于落盘。
      const UnlockOutcome unlock = sink_ == nullptr ? UnlockOutcome::Unavailable
                                                    : sink_->Unlock(request.password, &detail);
      last_unlock_outcome_ = unlock;
      if (unlock == UnlockOutcome::Ok) {
        ++applied_;
      } else {
        ++rejected_;
      }
      if (!WriteResponse(response, key_, Kind::UnlockAck, request.seq, AckFor(unlock),
                         unlock == UnlockOutcome::Ok ? std::string() : detail)) {
        return Status::Internal;
      }
      return Status::Ok;
    }
    case Kind::InjectKey:
      modifier_mismatch_ = !mods_.Observe(request.key);
      outcome = sink_->SwitchToActiveDesktop(&detail);
      if (outcome == Status::Ok) {
        outcome = sink_->InjectKey(request.key, &detail);
      }
      break;
    case Kind::InjectMouse:
      outcome = sink_->SwitchToActiveDesktop(&detail);
      if (outcome == Status::Ok) {
        outcome = sink_->InjectMouse(request.mouse, &detail);
      }
      break;
    default:
      ++rejected_;
      return Status::IoError;
  }
  if (outcome == Status::Ok) {
    ++applied_;
  } else {
    ++rejected_;
  }
  if (!WriteResponse(response, key_, ResponseKindFor(request.kind), request.seq, AckFor(outcome),
                     outcome == Status::Ok ? std::string() : detail)) {
    return Status::Internal;
  }
  return Status::Ok;
}

}  // namespace unlock
}  // namespace nycdesk
