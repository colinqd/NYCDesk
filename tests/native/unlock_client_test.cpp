// 宿主侧客户端 + 服务端处理器的单测：错 key 必拒、重放必拒、不可达即降级、拒绝不重试。
//
// 这一层就是宿主将来要接的那个类；管道换成内存假传输之后，「服务没装」「密钥不一致」
// 「服务明确拒绝」三种情形的**结论分类**都能在没有管理员权限的机器上验到。

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "unlock_fixture.hpp"
#include "nycdesk/unlock/client.hpp"
#include "nycdesk/unlock/protocol.hpp"

namespace {

using namespace nycdesk;
using namespace nycdesk::unlock;
using nycdesk::test_support::KeyWithSeed;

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
  Status StartLockScreen(const LockScreenStart& target, std::string* token,
                         std::string* detail) override {
    ++lock_start_calls;
    last_target = target;
    if (lock_start_status != Status::Ok) {
      if (detail != nullptr) *detail = "锁屏共享起不来";
      return lock_start_status;
    }
    if (token != nullptr) *token = lock_token;
    return Status::Ok;
  }
  Status StopLockScreen(std::string* /*detail*/) override {
    ++lock_stop_calls;
    return lock_stop_status;
  }

  Status desktop_status{Status::Ok};
  Status lock_start_status{Status::Ok};
  Status lock_stop_status{Status::Ok};
  std::string lock_token{"0123456789abcdef"};
  LockScreenStart last_target;
  int lock_start_calls{0};
  int lock_stop_calls{0};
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

// 握手交给真处理器（否则连不上就没法验后面的分类），之后的每条响应由子类决定。
// 为什么要这层：v2 起每条连接的第一帧是握手，任何「伪造响应」的用例都得先过握手这一关。
class PostHandshakeTransport : public PipeTransport {
 public:
  explicit PostHandshakeTransport(RequestHandler* handler) : handler_(handler) {}
  Status Connect(std::uint32_t) override { return Status::Ok; }
  Status Exchange(ByteSpan request, std::vector<std::uint8_t>* response, std::uint32_t) override {
    if (!handshaken_) {
      const Status status = handler_->Handle(request, response);
      handshaken_ = status == Status::Ok;
      return status;
    }
    return Answer(request, response);
  }
  void Close() override {}

 protected:
  virtual Status Answer(ByteSpan request, std::vector<std::uint8_t>* response) = 0;
  RequestHandler* handler_;

 private:
  bool handshaken_{false};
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

// 冒充服务的对端：它先占了同名管道，但没有会话密钥。它做的事只有一件——把收到的字节
// 全记下来（**这正是 v1 泄露口令的方式**：载荷是明文，HMAC 只保完整性）。
class ImpostorTransport : public PipeTransport {
 public:
  Status Connect(std::uint32_t) override { return Status::Ok; }
  Status Exchange(ByteSpan request, std::vector<std::uint8_t>* response, std::uint32_t) override {
    sent.insert(sent.end(), request.data, request.data + request.size);
    // 没有密钥，造不出能通过校验的帧：回空帧即可（真实冒充者会回任意字节）。
    response->clear();
    return Status::Ok;
  }
  void Close() override {}

  bool ContainsAscii(const std::string& needle) const {
    return std::search(sent.begin(), sent.end(), needle.begin(), needle.end()) != sent.end();
  }

  std::vector<std::uint8_t> sent;
};

KeyEvent Down(std::uint16_t scan, std::uint16_t mods) {
  KeyEvent event;
  event.scan_code = scan;
  event.mods = mods;
  event.down = true;
  return event;
}

TEST(unlock_client_start_lock_screen_returns_token) {
  const HmacKey key = KeyWithSeed(0x60);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  LockScreenStart target;
  target.x = -100;
  target.y = 0;
  target.width = 1920;
  target.height = 1080;
  target.max_fps = 15;
  const ClientResult result = client.StartLockScreen(target);
  CHECK(result.outcome == ClientOutcome::Ok);
  CHECK(result.detail == "0123456789abcdef");
  CHECK_EQ(sink.lock_start_calls, 1);
  CHECK_EQ(sink.last_target.x, static_cast<std::int32_t>(-100));
  CHECK_EQ(sink.last_target.width, static_cast<std::uint32_t>(1920));
}

TEST(unlock_client_start_lock_screen_unavailable_is_not_retried) {
  const HmacKey key = KeyWithSeed(0x61);
  FakeSink sink;
  sink.lock_start_status = Status::NotSupported;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);
  const ClientResult result = client.StartLockScreen(LockScreenStart{});
  CHECK(result.outcome == ClientOutcome::Rejected);
  CHECK(result.retryable() == false);
  CHECK_EQ(sink.lock_start_calls, 1);
}

TEST(unlock_client_stop_lock_screen_is_idempotent_at_sink) {
  const HmacKey key = KeyWithSeed(0x62);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);
  CHECK(client.StopLockScreen().outcome == ClientOutcome::Ok);
  CHECK(client.StopLockScreen().outcome == ClientOutcome::Ok);
  CHECK_EQ(sink.lock_stop_calls, 2);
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
  // 一次握手 + 一次 ping：v2 不握手就不会有请求被接受。
  CHECK_EQ(transport.exchange_calls, 2);
  CHECK_EQ(sink.key_calls, 0);
  CHECK_EQ(sink.desktop_calls, 0);
  // 序号从 1 起（0 在协议里是非法值），且握手本身占一帧：握手 = 1，ping = 2。
  CHECK_EQ(client.next_seq(), static_cast<std::uint64_t>(3));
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

// 握手过关之后，请求的响应可以被人为伪造（没有会话密钥的人造不出能验过的帧，
// 所以这里伪造的是「帧本身是垃圾」这一档）。
class CannedAnswerTransport : public PostHandshakeTransport {
 public:
  using PostHandshakeTransport::PostHandshakeTransport;
  std::vector<std::uint8_t> frame;

 protected:
  Status Answer(ByteSpan, std::vector<std::uint8_t>* response) override {
    *response = frame;
    return Status::Ok;
  }
};

TEST(unlock_client_garbage_response_is_not_success) {
  const HmacKey key = KeyWithSeed(0x19);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  CannedAnswerTransport transport(&handler);
  // 一帧既不是 Pong 也验不过 MAC 的字节：**绝不许**被当成成功。
  transport.frame = {0x4E, 0x59, 0x55, 0x49, 0x02, 0x81, 0x00, 0x00};
  UnlockClient client(&transport, key);
  const ClientResult result = client.Ping();
  CHECK(result.outcome == ClientOutcome::BadResponse);
  CHECK(result.outcome != ClientOutcome::Ok);

  // 握手正常、请求却一声不响：同样是 BadResponse（空帧不是任何结论）。
  // 用**新的**处理器接这条连接：RequestHandler 是一条连接的会话状态，复用它会先被 MAC 拒掉。
  FakeSink other_sink;
  RequestHandler other_handler(&other_sink, key);
  CannedAnswerTransport silent(&other_handler);
  UnlockClient second(&silent, key);
  CHECK(second.Ping().outcome == ClientOutcome::BadResponse);
}

// 把第二条请求原样换成第一条请求的字节：MAC 合法（同一把会话密钥），只有序号能拦。
class ReplayTransport : public PostHandshakeTransport {
 public:
  using PostHandshakeTransport::PostHandshakeTransport;

 protected:
  Status Answer(ByteSpan request, std::vector<std::uint8_t>* response) override {
    if (captured.empty()) {
      captured.assign(request.data, request.data + request.size);
      return handler_->Handle(request, response);
    }
    return handler_->Handle(MakeSpan(captured.data(), captured.size()), response);
  }

 private:
  std::vector<std::uint8_t> captured;
};

TEST(unlock_client_replay_is_rejected) {
  const HmacKey key = KeyWithSeed(0x1A);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  ReplayTransport transport(&handler);
  UnlockClient client(&transport, key);

  CHECK(client.InjectKey(Down(0x1E, 0), 0).outcome == ClientOutcome::Ok);
  CHECK_EQ(sink.key_calls, 1);

  // 第二次请求被换回第一条的字节：服务端回 Replay，而那条响应的 seq 是**第一条**的，
  // 客户端因此不能把任何结论记到当前请求上（BadResponse）。两条都必须是非成功。
  const ClientResult replayed = client.InjectKey(Down(0x1E, 0), 0);
  CHECK(replayed.outcome == ClientOutcome::BadResponse);
  CHECK(replayed.outcome != ClientOutcome::Ok);
  // 第二条键**没有**落到注入后端。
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

TEST(unlock_client_slot_busy_is_reported_as_busy_not_unavailable) {
  // 服务侧注入槽被锁屏画面输入占着时回 UnlockOutcome::Busy：宿主那一侧必须收到
  // AckStatus::Busy（→ UnlockResult::Busy → 本次自动尝试记成「跳过」，不消耗预算）。
  // 把它洗成 Unavailable 的代价是每次碰撞都白吃一次连续失败预算。
  const HmacKey key = KeyWithSeed(0x3B);
  FakeSink sink;
  sink.unlock_outcome = UnlockOutcome::Busy;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  const ClientResult result = client.Unlock("fake-password");
  CHECK(result.outcome == ClientOutcome::Rejected);
  CHECK_EQ(static_cast<int>(result.ack), static_cast<int>(AckStatus::Busy));
  CHECK(!result.detail.empty());
  // 没有真的执行：口令到了服务端，但服务端一个字符都没注入（这里用假 sink 表达）。
  CHECK_EQ(sink.unlock_calls, 1);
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

// —— 口令不许发给没有证明过身份的对端（v2 握手的唯一目的）——
TEST(unlock_client_password_never_reaches_an_unauthenticated_peer) {
  const HmacKey key = KeyWithSeed(0x2A);
  FakeSink sink;
  ImpostorTransport transport;
  UnlockClient client(&transport, key);

  const std::string password = "hunter2-明文口令";
  const ClientResult result = client.Unlock(password);

  // 结论必须是「身份没确认」：这一类失败不许被洗成超时/网络错误并被重试。
  CHECK(result.outcome == ClientOutcome::AuthenticationFailed);
  CHECK(!result.retryable());
  CHECK(!result.degradable_to_local());
  // 真正要守的那条：冒充者的字节流里**没有**口令。v1 在这里是红的（载荷明文）。
  CHECK(!transport.ContainsAscii(password));
  CHECK(!transport.ContainsAscii("hunter2"));
}

// 握手成功之前，服务端一个请求都不许执行。
TEST(unlock_service_handler_executes_nothing_before_handshake) {
  const HmacKey key = KeyWithSeed(0x2B);
  FakeSink sink;
  RequestHandler handler(&sink, key);

  Request ping;
  ping.kind = Kind::Ping;
  ping.seq = 1;
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, ping, &frame) == Status::Ok);

  std::vector<std::uint8_t> response;
  // 没握手就发来的请求：**不回包**（未认证的对端不该拿到任何可观测信号），连接断开。
  CHECK(handler.Handle(MakeSpan(frame.data(), frame.size()), &response) == Status::IoError);
  CHECK(response.empty());
  CHECK(!handler.handshaken());

  Request unlock;
  unlock.kind = Kind::Unlock;
  unlock.seq = 2;
  unlock.password = "pw";
  std::vector<std::uint8_t> unlock_frame;
  CHECK(EncodeRequest(key, unlock, &unlock_frame) == Status::Ok);
  std::vector<std::uint8_t> unlock_response;
  CHECK(handler.Handle(MakeSpan(unlock_frame.data(), unlock_frame.size()),
                       &unlock_response) == Status::IoError);
  CHECK_EQ(sink.unlock_calls, 0);
  CHECK_EQ(handler.unlock_attempts(), static_cast<std::uint64_t>(0));
}

// 握手只做一次：后续请求复用同一条会话密钥，不是每条请求都握手。
TEST(unlock_client_handshakes_once_per_connection) {
  const HmacKey key = KeyWithSeed(0x2C);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  CHECK(client.Ping().outcome == ClientOutcome::Ok);
  CHECK(client.InjectKey(Down(0x1E, 0), 0).outcome == ClientOutcome::Ok);
  CHECK(handler.handshaken());
  // 一次握手 + 两次请求。
  CHECK_EQ(transport.exchange_calls, 3);
}

TEST(unlock_client_caps_reports_service_capabilities) {
  const HmacKey key = KeyWithSeed(0x61);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  std::uint32_t caps = 0;
  const ClientResult result = client.Caps(&caps);
  CHECK(result.outcome == ClientOutcome::Ok);
  CHECK((caps & kCapsUnlock) != 0);
  CHECK((caps & kCapsLockScreenShare) != 0);
  // 只是问能力：一条锁屏共享请求都没有发出去。
  CHECK_EQ(sink.lock_start_calls, 0);
}

TEST(unlock_client_caps_old_service_is_a_failure_not_zero_caps) {
  // 旧服务（2026-12-05 那份）不认识 GetCaps，会在解码处判 BadKind 直接断链。
  // 这里用「握手之后一律断链」的传输模拟：结论必须是失败，而不是 Ok + caps=0 ——
  // 后者会让宿主以为「服务声明自己什么都不会」，从而把「组件过旧」显示成「能力不支持」。
  class DropAfterHandshake : public PostHandshakeTransport {
   public:
    explicit DropAfterHandshake(RequestHandler* handler) : PostHandshakeTransport(handler) {}

   protected:
    Status Answer(ByteSpan, std::vector<std::uint8_t>* /*response*/) override {
      return Status::IoError;
    }
  };

  const HmacKey key = KeyWithSeed(0x62);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  DropAfterHandshake transport(&handler);
  UnlockClient client(&transport, key);

  std::uint32_t caps = 1234;  // 调用方给的初值必须被清掉，不许当成结果漏出去。
  const ClientResult result = client.Caps(&caps);
  CHECK(result.outcome != ClientOutcome::Ok);
  CHECK_EQ(caps, static_cast<std::uint32_t>(0));
}

// 请求字段非法导致编码失败时，半握手的连接必须关掉（NYCD-352 F-11）。
// 红证：旧实现直接 return，transport.close_calls 为 0。
TEST(unlock_client_encode_failure_closes_connection) {
  const HmacKey key = KeyWithSeed(0x33);
  FakeSink sink;
  RequestHandler handler(&sink, key);
  LoopbackTransport transport(&handler);
  UnlockClient client(&transport, key);

  LockScreenStart invalid;
  invalid.max_fps = 0;  // EncodeLockScreenStartBody 拒绝
  const ClientResult result = client.StartLockScreen(invalid);
  CHECK(result.outcome == ClientOutcome::BadResponse);
  CHECK_EQ(result.status, Status::InvalidArgument);
  CHECK_EQ(transport.close_calls, 1);
  CHECK_EQ(sink.lock_start_calls, 0);
}
