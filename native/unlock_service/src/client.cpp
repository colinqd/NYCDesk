// 宿主侧客户端与服务端请求处理器（纯逻辑）。

#include "nycdesk/unlock/client.hpp"

#include <array>
#include <cstdio>
#include <utility>

#include "nycdesk/common/redact.hpp"
#include "nycdesk/crypto/random.hpp"
#include "nycdesk/crypto/sha2.hpp"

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
    case Kind::StartLockScreen:
    case Kind::StopLockScreen:
      return Kind::LockScreenAck;
    case Kind::GetCaps:
      return Kind::CapsAck;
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
    case UnlockOutcome::Busy:
      // 槽位忙：这一次一个字符都没打出去，必须让宿主分得清它和「执行端不可用」。
      return AckStatus::Busy;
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
    case Status::Busy:
      // 注入槽被另一路占着（锁屏画面输入 / 解锁）：这一次没打出去，稍后重试即可。
      return AckStatus::Busy;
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

ClientResult UnlockClient::Handshake(std::uint32_t timeout_ms) {
  ClientResult result;
  Request hello;
  hello.kind = Kind::Hello;
  hello.seq = ++seq_;
  if (crypto::RandomBytes(hello.client_nonce.data(), hello.client_nonce.size()) != Status::Ok) {
    result.outcome = ClientOutcome::BadResponse;
    result.status = Status::Internal;
    result.detail = "拿不到握手随机数";
    return result;
  }
  std::vector<std::uint8_t> frame;
  if (EncodeRequest(key_, hello, &frame) != Status::Ok) {
    result.outcome = ClientOutcome::BadResponse;
    result.status = Status::Internal;
    result.detail = "握手帧编码失败";
    return result;
  }
  std::vector<std::uint8_t> reply;
  const Status exchanged =
      transport_->Exchange(MakeSpan(frame.data(), frame.size()), &reply, timeout_ms);
  if (exchanged != Status::Ok) {
    result.status = exchanged;
    result.outcome = ClientOutcome::TransportError;
    result.detail = "握手未完成";
    return result;
  }
  Response response;
  const Decoded decoded = DecodeResponse(key_, MakeSpan(reply.data(), reply.size()), &response);
  if (!decoded.ok() || response.kind != Kind::HelloAck || response.seq != hello.seq) {
    // 对端连「自己是谁」都证明不了（或者根本不是一个解锁服务）：在发任何请求之前止步。
    // 这一条必须是最内层的短路——口令一旦发出去就收不回来。
    result.outcome = ClientOutcome::AuthenticationFailed;
    result.status = Status::IoError;
    result.detail = "服务端未能证明持有会话密钥";
    return result;
  }
  if (!VerifyHelloAck(key_, MakeSpan(hello.client_nonce.data(), hello.client_nonce.size()),
                      MakeSpan(response.server_nonce.data(), response.server_nonce.size()),
                      MakeSpan(response.proof.data(), response.proof.size()), &session_key_)) {
    result.outcome = ClientOutcome::AuthenticationFailed;
    result.status = Status::IoError;
    result.detail = "服务端握手证明不对（会话密钥不一致）";
    return result;
  }
  handshaken_ = true;
  result.outcome = ClientOutcome::Ok;
  result.status = Status::Ok;
  return result;
}

ClientResult UnlockClient::Send(Request* request, Kind expected_response,
                                std::uint32_t timeout_ms) {
  if (request == nullptr) {
    ClientResult invalid;
    invalid.outcome = ClientOutcome::BadResponse;
    invalid.detail = "没有请求";
    return invalid;
  }
  ClientResult result;
  if (transport_ == nullptr) {
    result.outcome = ClientOutcome::BadResponse;
    result.detail = "没有传输层";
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
  if (!handshaken_) {
    const ClientResult hello = Handshake(timeout_ms);
    if (hello.outcome != ClientOutcome::Ok) {
      transport_->Close();
      return hello;
    }
  }
  // 序号在握手之后才分配：握手本身也是这条连接上的一帧，线上顺序必须单调递增，
  // 否则请求会被服务端的重放守卫当成「回退」拒掉（v2 的第一版就是这么红的）。
  request->seq = ++seq_;
  // 真正的请求必须用**握手派生出来的会话密钥**封帧：冒充者拿不到这把密钥，也就既验不了
  // 我们的请求，也没法让它的响应通过我们的校验。
  std::vector<std::uint8_t> frame;
  if (EncodeRequest(session_key_, *request, &frame) != Status::Ok) {
    result.outcome = ClientOutcome::BadResponse;
    result.status = Status::InvalidArgument;
    result.detail = "请求字段非法，未发送";
    // 与其它失败路径同口径：半握手的连接不留着（NYCD-352 F-11）。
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
  const Decoded decoded = DecodeResponse(session_key_, MakeSpan(reply.data(), reply.size()), &response);
  if (!decoded.ok()) {
    // 消息坏了或 MAC 不对：对端拿不出我们能验的响应，就等于身份没被确认。
    result.outcome = decoded.reject == Reject::BadMac ? ClientOutcome::AuthenticationFailed
                                                      : ClientOutcome::BadResponse;
    result.detail = decoded.reject == Reject::BadMac ? "响应校验失败（会话密钥不一致）"
                                                     : "响应格式非法";
    transport_->Close();
    return result;
  }
  if (response.kind != expected_response || response.seq != request->seq) {
    result.outcome = ClientOutcome::BadResponse;
    result.detail = "响应与请求不对应";
    transport_->Close();
    return result;
  }
  result.status = Status::Ok;
  result.ack = response.status;
  result.detail = response.detail;
  result.caps = response.caps;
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
  return Send(&request, Kind::Pong, timeout_ms);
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
  request.key = event;
  return Send(&request, Kind::KeyAck, timeout_ms);
}

ClientResult UnlockClient::InjectMouse(const MouseEvent& event, std::uint32_t timeout_ms) {
  Request request;
  request.kind = Kind::InjectMouse;
  request.mouse = event;
  return Send(&request, Kind::MouseAck, timeout_ms);
}

namespace {

// 打一行跨跳长度。明文只交给 RedactedLengthTag，日志语句里只剩长度
// （见 nycdesk/common/redact.hpp 的理由：sha8 与扫描码都可以被还原）。
void LogHop(const char* hop, const std::string& length_tag) {
  std::fprintf(stderr, "pwd_hop=%s %s\n", hop, length_tag.c_str());
  std::fflush(stderr);
}

}  // namespace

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
  request.password = password;
  const ClientResult result = Send(&request, Kind::UnlockAck, timeout_ms);
  ZeroizeString(&request.password);
  return result;
}

ClientResult UnlockClient::StartLockScreen(const LockScreenStart& target,
                                           std::uint32_t timeout_ms) {
  Request request;
  request.kind = Kind::StartLockScreen;
  request.lock_screen = target;
  return Send(&request, Kind::LockScreenAck, timeout_ms);
}

ClientResult UnlockClient::StopLockScreen(std::uint32_t timeout_ms) {
  Request request;
  request.kind = Kind::StopLockScreen;
  return Send(&request, Kind::LockScreenAck, timeout_ms);
}

ClientResult UnlockClient::Caps(std::uint32_t* caps, std::uint32_t timeout_ms) {
  if (caps == nullptr) {
    ClientResult invalid;
    invalid.outcome = ClientOutcome::BadResponse;
    invalid.status = Status::InvalidArgument;
    invalid.detail = "没有能力输出";
    return invalid;
  }
  *caps = 0;
  Request request;
  request.kind = Kind::GetCaps;
  ClientResult result = Send(&request, Kind::CapsAck, timeout_ms);
  if (result.outcome == ClientOutcome::Ok) {
    *caps = result.caps;
  }
  return result;
}

Status ClassifyLockShareCaps(const ClientResult& result, std::uint32_t bits,
                             session::LockShareFailure* failure, std::string* detail) {
  const auto set_failure = [failure](session::LockShareFailure value) {
    if (failure != nullptr) {
      *failure = value;
    }
  };
  if (result.outcome == ClientOutcome::ServiceUnavailable) {
    if (detail != nullptr) {
      *detail = "解锁助手服务不可达（未安装或未运行），请在设置页安装或启动解锁服务";
    }
    set_failure(session::LockShareFailure::ServiceUnavailable);
    return Status::NotSupported;
  }
  if (result.status == Status::Timeout) {
    // 管道通了但没在能力查询的超时内回包：服务活着、只是忙（正在注入或启停共享）。
    // 重试有用，所以报 Busy，而不是让它看起来像能力缺失。
    if (detail != nullptr) {
      *detail = "解锁服务忙（另一次解锁或共享正在进行），请稍后重试";
    }
    set_failure(session::LockShareFailure::ServiceBusy);
    return Status::Busy;
  }
  if (result.outcome != ClientOutcome::Ok || (bits & kCapsLockScreenShare) == 0) {
    // 连上了却说不清能力，或明确没有锁屏共享位：这才是「组件过旧/不匹配」。
    if (detail != nullptr) {
      *detail = "解锁服务组件过旧或不匹配：不支持锁屏画面共享，请在设置页重新安装解锁服务";
    }
    set_failure(session::LockShareFailure::ServiceTooOld);
    return Status::NotSupported;
  }
  set_failure(session::LockShareFailure::None);
  return Status::Ok;
}

RequestHandler::RequestHandler(Sink* sink, const HmacKey& key)
    : sink_(sink), key_(key), session_key_(key) {}

Status RequestHandler::HandleHello(ByteSpan frame, std::vector<std::uint8_t>* response) {
  Request hello;
  const Decoded decoded = DecodeRequest(key_, frame, &hello);
  if (!decoded.ok()) {
    if (decoded.reject == Reject::BadMac) {
      mac_failed_ = true;
    }
    ++rejected_;
    return Status::IoError;
  }
  // 握手之前只接受 Hello。不认识的其他帧**不回包**：此刻对端还没被认成「宿主」，
  // 回一帧就是给未认证的对端一个可观测的信号（管道名对同机其他进程并非秘密）。
  if (hello.kind != Kind::Hello || !replay_.Accept(hello.seq)) {
    ++rejected_;
    return Status::IoError;
  }
  std::array<std::uint8_t, kNonceBytes> server_nonce{};
  if (crypto::RandomBytes(server_nonce.data(), server_nonce.size()) != Status::Ok) {
    ++rejected_;
    return Status::Internal;
  }
  Response ack;
  ack.seq = hello.seq;
  if (BuildHelloAck(key_, MakeSpan(hello.client_nonce.data(), hello.client_nonce.size()),
                    server_nonce, &ack, &session_key_) != Status::Ok) {
    ++rejected_;
    return Status::Internal;
  }
  handshaken_ = true;
  if (EncodeResponse(key_, ack, response) != Status::Ok) {
    return Status::Internal;
  }
  return Status::Ok;
}

Status RequestHandler::Handle(ByteSpan frame, std::vector<std::uint8_t>* response) {
  if (!handshaken_) {
    return HandleHello(frame, response);
  }
  Request request;
  const Decoded decoded = DecodeRequest(session_key_, frame, &request);
  if (!decoded.ok()) {
    // 解码失败一律断开且不回包：MAC 不对说明双方密钥不同（回包对方也验不过），
    // 其余解码失败说明帧边界已不可信（继续读只会把垃圾当消息）。
    if (decoded.reject == Reject::BadMac) {
      mac_failed_ = true;
    }
    ++rejected_;
    return Status::IoError;
  }
  // 解码成功即盯住口令的生命周期：重放拒绝与注入后端不可用两条早退也要清零，
  // 不能因为「这条请求不执行」就把明文留在堆上。
  PasswordGuard password_guard(&request.password);
  if (!replay_.Accept(request.seq)) {
    ++rejected_;
    if (!WriteResponse(response, session_key_, ResponseKindFor(request.kind), request.seq, AckStatus::Replay,
                       "序号未递增")) {
      return Status::Internal;
    }
    return Status::Ok;
  }
  if (sink_ == nullptr) {
    ++rejected_;
    return WriteResponse(response, session_key_, ResponseKindFor(request.kind), request.seq,
                         AckStatus::Internal, "注入后端不可用")
               ? Status::Ok
               : Status::Internal;
  }
  std::string detail;
  Status outcome = Status::Ok;
  switch (request.kind) {
    case Kind::Ping:
      break;
    case Kind::Unlock: {
      // 只在 Unlock 上打跨跳长度：Ping/键鼠请求没有口令，旧代码给它们打空串指纹
      // 把正常日志刷满、真事件反而被淹掉（NYCD-352 F-04）。
      {
        const std::string hop = RedactedLengthTag(request.password);
        LogHop("service", hop);
      }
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
      if (!WriteResponse(response, session_key_, Kind::UnlockAck, request.seq, AckFor(unlock),
                         unlock == UnlockOutcome::Ok ? std::string() : detail)) {
        return Status::Internal;
      }
      return Status::Ok;
    }
    case Kind::StartLockScreen: {
      std::string token;
      const Status started = sink_->StartLockScreen(request.lock_screen, &token, &detail);
      if (!WriteResponse(response, session_key_, Kind::LockScreenAck, request.seq,
                         AckFor(started), started == Status::Ok ? token : detail)) {
        return Status::Internal;
      }
      return Status::Ok;
    }
    case Kind::StopLockScreen: {
      const Status stopped = sink_->StopLockScreen(&detail);
      if (!WriteResponse(response, session_key_, Kind::LockScreenAck, request.seq,
                         AckFor(stopped), stopped == Status::Ok ? std::string() : detail)) {
        return Status::Internal;
      }
      return Status::Ok;
    }
    case Kind::GetCaps: {
      Response reply;
      reply.kind = Kind::CapsAck;
      reply.seq = request.seq;
      reply.status = AckStatus::Ok;
      reply.caps = kServiceCaps;
      return EncodeResponse(session_key_, reply, response) == Status::Ok ? Status::Ok
                                                                        : Status::Internal;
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
  if (!WriteResponse(response, session_key_, ResponseKindFor(request.kind), request.seq, AckFor(outcome),
                     outcome == Status::Ok ? std::string() : detail)) {
    return Status::Internal;
  }
  return Status::Ok;
}

}  // namespace unlock
}  // namespace nycdesk
