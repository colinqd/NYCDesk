// 宿主侧客户端 + 服务端处理器的单测：错 key 必拒、重放必拒、不可达即降级、拒绝不重试。
//
// 这一层就是宿主将来要接的那个类；管道换成内存假传输之后，「服务没装」「密钥不一致」
// 「服务明确拒绝」三种情形的**结论分类**都能在没有管理员权限的机器上验到。

#include <cstdint>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/unlock/client.hpp"
#include "nycdesk/unlock/protocol.hpp"

namespace {

using namespace nycdesk;
using namespace nycdesk::unlock;

HmacKey KeyWithSeed(std::uint8_t seed) {
  HmacKey key;
  for (std::size_t index = 0; index < key.bytes.size(); ++index) {
    key.bytes[index] = static_cast<std::uint8_t>(seed + index);
  }
  return key;
}

class FakeSink : public RequestHandler::Sink {
 public:
  Status SwitchToActiveDesktop(std::string* detail) override {
    ++desktop_calls;
    if (desktop_status != Status::Ok && detail != nullptr) {
      *detail = "桌面不可用";
    }
    return desktop_status;
  }
  Status InjectKey(const KeyEvent& event, std::string* detail) override {
    ++key_calls;
    last_key = event;
    if (key_status != Status::Ok && detail != nullptr) {
      *detail = "键盘注入失败";
    }
    return key_status;
  }
  Status InjectMouse(const MouseEvent& event, std::string* detail) override {
    ++mouse_calls;
    last_mouse = event;
    if (mouse_status != Status::Ok && detail != nullptr) {
      *detail = "鼠标注入失败";
    }
    return mouse_status;
  }
  UnlockOutcome Unlock(const std::string& password, std::string* detail) override {
    ++unlock_calls;
    last_password = password;
    if (unlock_outcome != UnlockOutcome::Ok && detail != nullptr) {
      *detail = "不可用或口令被拒";
    }
    return unlock_outcome;
  }

  Status desktop_status{Status::Ok};
  Status key_status{Status::Ok};
  Status mouse_status{Status::Ok};
  UnlockOutcome unlock_outcome{UnlockOutcome::Ok};
  int unlock_calls{0};
  std::string last_password;
  int desktop_calls{0};
  int key_calls{0};
  int mouse_calls{0};
  KeyEvent last_key;
  MouseEvent last_mouse;
};

// 把请求直接交给处理器：等价于「服务在场且密钥正确」。
class LoopbackTransport : public PipeTransport {
 public:
  explicit LoopbackTransport(RequestHandler* handler) : handler_(handler) {}
  Status Connect(std::uint32_t) override {
    ++connect_calls;
    return connect_status;
  }
  Status Exchange(ByteSpan request, std::vector<std::uint8_t>* response, std::uint32_t) override {
    ++exchange_calls;
    if (handler_ == nullptr) {
      return Status::IoError;
    }
    return handler_->Handle(request, response);
  }
  void Close() override { ++close_calls; }

  Status connect_status{Status::Ok};
  int connect_calls{0};
  int exchange_calls{0};
  int close_calls{0};

 private:
  RequestHandler* handler_;
};

// 固定回一帧（用于伪造「对端签名不对」「回错类型」这类处理器造不出来的响应）。
class StaticResponseTransport : public PipeTransport {
 public:
  Status Connect(std::uint32_t) override { return Status::Ok; }
  Status Exchange(ByteSpan, std::vector<std::uint8_t>* response, std::uint32_t) override {
    *response = frame;
    return Status::Ok;
  }
  void Close() override {}
  std::vector<std::uint8_t> frame;
};

KeyEvent Down(std::uint16_t scan, std::uint16_t mods) {
  KeyEvent event;
  event.scan_code = scan;
  event.mods = mods;
  event.down = true;
  return event;
}

}  // namespace

TEST(unlock_client_ping_roundtrip) {
  const HmacKey key = KeyWithSeed(0x11);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  const ClientResult result = client.Ping();
  CHECK(result.outcome == ClientOutcome::Ok);
  CHECK_EQ(static_cast<int>(result.ack), static_cast<int>(AckStatus::Ok));
  CHECK_EQ(transport.exchange_calls, 1);
  CHECK_EQ(sink.key_calls, 0);
  CHECK_EQ(sink.desktop_calls, 0);
  // 序号从 1 起：0 在协议里是非法值。
  CHECK_EQ(client.next_seq(), static_cast<std::uint64_t>(2));
}

TEST(unlock_client_injections_reach_sink) {
  const HmacKey key = KeyWithSeed(0x12);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  const ClientResult keyed = client.InjectKey(Down(0x1E, kModifierCtrl));
  CHECK(keyed.outcome == ClientOutcome::Ok);
  CHECK_EQ(sink.key_calls, 1);
  CHECK_EQ(sink.last_key.scan_code, static_cast<std::uint16_t>(0x1E));
  CHECK_EQ(sink.last_key.mods, static_cast<std::uint16_t>(kModifierCtrl));

  MouseEvent wheel;
  wheel.action = MouseEvent::Action::Wheel;
  wheel.wheel = 120;
  const ClientResult wheeled = client.InjectMouse(wheel);
  CHECK(wheeled.outcome == ClientOutcome::Ok);
  CHECK_EQ(sink.mouse_calls, 1);
  CHECK_EQ(sink.last_mouse.wheel, static_cast<std::int32_t>(120));
  // 每次都先切桌面：桌面可能已经被别的会话切走了（锁屏就是最常见的一次）。
  CHECK_EQ(sink.desktop_calls, 2);
}

TEST(unlock_client_missing_service_degrades) {
  FakeSink sink;
  const HmacKey key = KeyWithSeed(0x13);
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  transport.connect_status = Status::NotFound;
  UnlockClient client(&transport, key);

  const ClientResult result = client.Ping();
  CHECK(result.outcome == ClientOutcome::ServiceUnavailable);
  CHECK(result.retryable());
  // 只有「服务没装/没起」可以降级到直连 WinInput；认证失败绝不在其中。
  CHECK(result.degradable_to_local());
  CHECK_EQ(transport.exchange_calls, 0);
}

TEST(unlock_client_timeout_is_not_a_verdict_on_identity) {
  FakeSink sink;
  const HmacKey key = KeyWithSeed(0x14);
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  transport.connect_status = Status::Timeout;
  UnlockClient client(&transport, key);

  const ClientResult result = client.Ping();
  CHECK(result.outcome == ClientOutcome::TransportError);
  CHECK(result.retryable());
  CHECK(!result.degradable_to_local());
}

TEST(unlock_client_wrong_key_is_rejected_by_service) {
  FakeSink sink;
  RequestHandler handler(&sink, KeyWithSeed(0x15));
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, KeyWithSeed(0x16));

  const ClientResult result = client.InjectKey(Down(0x1E, 0));
  CHECK(result.outcome != ClientOutcome::Ok);
  // 服务侧：MAC 不对 → 断开、不回包、一次注入都不做。
  CHECK(handler.mac_failed());
  CHECK_EQ(handler.applied(), static_cast<std::uint64_t>(0));
  CHECK_EQ(sink.key_calls, 0);
}

TEST(unlock_client_response_signed_with_other_key_is_auth_failure) {
  const HmacKey other = KeyWithSeed(0x17);
  Response response;
  response.kind = Kind::Pong;
  response.seq = 1;
  response.status = AckStatus::Ok;
  StaticResponseTransport transport;
  CHECK(EncodeResponse(other, response, &transport.frame) == Status::Ok);
  UnlockClient client(&transport, KeyWithSeed(0x18));

  const ClientResult result = client.Ping();
  CHECK(result.outcome == ClientOutcome::AuthenticationFailed);
  // 身份类失败必须**不可重试**：重连不会让错的密钥变对（NYCD-34 的教训）。
  CHECK(!result.retryable());
  CHECK(!result.degradable_to_local());
}

TEST(unlock_client_mismatched_response_is_bad_response) {
  const HmacKey key = KeyWithSeed(0x19);
  Response response;
  // 期望 Pong，却回 KeyAck：说明对端处理错乱或有人在转发，不能当成功。
  response.kind = Kind::KeyAck;
  response.seq = 1;
  StaticResponseTransport transport;
  CHECK(EncodeResponse(key, response, &transport.frame) == Status::Ok);
  UnlockClient client(&transport, key);
  CHECK(client.Ping().outcome == ClientOutcome::BadResponse);

  // 序号对不上同样不算成功。
  Response wrong_seq;
  wrong_seq.kind = Kind::Pong;
  wrong_seq.seq = 99;
  CHECK(EncodeResponse(key, wrong_seq, &transport.frame) == Status::Ok);
  UnlockClient second(&transport, key);
  CHECK(second.Ping().outcome == ClientOutcome::BadResponse);
}

TEST(unlock_client_replay_is_rejected) {
  const HmacKey key = KeyWithSeed(0x1A);
  FakeSink sink;
  RequestHandler handler(&sink, key);

  Request request;
  request.kind = Kind::InjectKey;
  request.seq = 5;
  request.key = Down(0x1E, 0);
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);

  std::vector<std::uint8_t> first;
  CHECK(handler.Handle(MakeSpan(frame.data(), frame.size()), &first) == Status::Ok);
  Response first_response;
  CHECK(DecodeResponse(key, MakeSpan(first.data(), first.size()), &first_response).ok());
  CHECK(first_response.status == AckStatus::Ok);
  CHECK_EQ(sink.key_calls, 1);

  // 同一帧再放一次：MAC 是合法的，只有序号能拦。
  std::vector<std::uint8_t> second;
  CHECK(handler.Handle(MakeSpan(frame.data(), frame.size()), &second) == Status::Ok);
  Response second_response;
  CHECK(DecodeResponse(key, MakeSpan(second.data(), second.size()), &second_response).ok());
  CHECK(second_response.status == AckStatus::Replay);
  CHECK_EQ(sink.key_calls, 1);
}

TEST(unlock_client_sink_failure_is_reported_not_swallowed) {
  const HmacKey key = KeyWithSeed(0x1B);
  FakeSink sink;
  sink.key_status = Status::IoError;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  const ClientResult result = client.InjectKey(Down(0x1E, 0));
  CHECK(result.outcome == ClientOutcome::Rejected);
  CHECK_EQ(static_cast<int>(result.ack), static_cast<int>(AckStatus::InjectFailed));
  CHECK(!result.detail.empty());
  CHECK(!result.retryable());
}

TEST(unlock_client_cross_session_desktop_is_reported_as_unsupported) {
  const HmacKey key = KeyWithSeed(0x1C);
  FakeSink sink;
  sink.desktop_status = Status::NotSupported;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  const ClientResult result = client.InjectMouse(MouseEvent{});
  CHECK(result.outcome == ClientOutcome::Rejected);
  CHECK_EQ(static_cast<int>(result.ack), static_cast<int>(AckStatus::UnsupportedDesktop));
  // 桌面切不过去时**不能**继续发注入：否则会落在错误的桌面上（用户什么也看不到）。
  CHECK_EQ(sink.mouse_calls, 0);
}

TEST(unlock_client_modifier_mismatch_is_observed) {
  const HmacKey key = KeyWithSeed(0x1D);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  CHECK(client.InjectKey(Down(0x1D, kModifierCtrl)).outcome == ClientOutcome::Ok);
  CHECK(!handler.modifier_mismatch());
  // 宿主报「Ctrl 还按着」，而本端刚把它抬起：不一致要被记录下来。
  KeyEvent ctrl_up;
  ctrl_up.scan_code = 0x1D;
  ctrl_up.mods = kModifierCtrl;
  ctrl_up.down = false;
  CHECK(client.InjectKey(ctrl_up).outcome == ClientOutcome::Ok);
  KeyEvent letter = Down(0x1E, kModifierCtrl);
  CHECK(client.InjectKey(letter).outcome == ClientOutcome::Ok);
  CHECK(handler.modifier_mismatch());
}

TEST(unlock_client_rejects_invalid_local_fields) {
  const HmacKey key = KeyWithSeed(0x1E);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  KeyEvent zero;
  zero.scan_code = 0;
  const ClientResult result = client.InjectKey(zero);
  CHECK(result.outcome == ClientOutcome::BadResponse);
  CHECK_EQ(result.status, Status::InvalidArgument);
  // 本地就拦住，一个字节都不发。
  CHECK_EQ(transport.exchange_calls, 0);
}


TEST(unlock_client_password_reaches_the_sink) {
  const HmacKey key = KeyWithSeed(0x20);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  const ClientResult result = client.Unlock("pw-测试-1234");
  CHECK(result.outcome == ClientOutcome::Ok);
  CHECK_EQ(sink.unlock_calls, 1);
  // 口令逐字节到达注入后端（服务端处理完由 PasswordGuard 清零，见 client.cpp）。
  CHECK(sink.last_password == "pw-测试-1234");
  CHECK_EQ(handler.unlock_attempts(), static_cast<std::uint64_t>(1));
  CHECK(handler.last_unlock_outcome() == UnlockOutcome::Ok);
}

TEST(unlock_client_wrong_password_is_not_retryable) {
  const HmacKey key = KeyWithSeed(0x21);
  FakeSink sink;
  sink.unlock_outcome = UnlockOutcome::WrongPassword;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  const ClientResult result = client.Unlock("bad");
  CHECK(result.outcome == ClientOutcome::Rejected);
  CHECK_EQ(static_cast<int>(result.ack), static_cast<int>(AckStatus::WrongPassword));
  // 口令被拒**不许自动重试**：Windows 账户锁定策略会把重试变成事故。
  CHECK(!result.retryable());
  CHECK(!result.detail.empty());
}

TEST(unlock_client_not_locked_is_refused_explicitly) {
  const HmacKey key = KeyWithSeed(0x22);
  FakeSink sink;
  sink.unlock_outcome = UnlockOutcome::NotLocked;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  const ClientResult result = client.Unlock("pw");
  CHECK_EQ(static_cast<int>(result.ack), static_cast<int>(AckStatus::NotLocked));
  CHECK(!result.retryable());
}

TEST(unlock_client_unavailable_is_distinct_from_wrong_password) {
  const HmacKey key = KeyWithSeed(0x23);
  FakeSink sink;
  sink.unlock_outcome = UnlockOutcome::Unavailable;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  const ClientResult result = client.Unlock("pw");
  CHECK_EQ(static_cast<int>(result.ack), static_cast<int>(AckStatus::Unavailable));
  // 「本端做不了」与「口令不对」是两种处置：前者要用户去装服务/换环境，
  // 后者要用户检查密码。混成一个值会让用户一直重试口令。
  CHECK(!result.degradable_to_local());
  CHECK(!result.retryable());
}

TEST(unlock_client_refuses_empty_or_oversized_password_locally) {
  const HmacKey key = KeyWithSeed(0x24);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  const ClientResult empty = client.Unlock("");
  CHECK(empty.outcome == ClientOutcome::BadResponse);
  CHECK_EQ(transport.exchange_calls, 0);

  const ClientResult huge = client.Unlock(std::string(kMaxPasswordBytes + 1, 'x'));
  CHECK(huge.outcome == ClientOutcome::BadResponse);
  CHECK_EQ(transport.exchange_calls, 0);
  CHECK_EQ(sink.unlock_calls, 0);
}
