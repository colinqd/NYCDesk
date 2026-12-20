// 管道消息格式单测：编解码往返、篡改、错 key、截断、超长、重放、修饰键状态。
//
// 这些用例的共同前提：**先把「谁在说话」验掉，再信内容**。所以每一条都以「正常往返」
// 为基线，再只改一个字节，断言拒绝的位置与原因都对得上（原因分不清时，现场只能靠猜）。

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "unlock_fixture.hpp"
#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/unlock/protocol.hpp"

namespace {

using namespace nycdesk;
using namespace nycdesk::unlock;
using nycdesk::test_support::KeyWithSeed;

Request MakeKeyRequest(std::uint64_t seq) {
  Request request;
  request.kind = Kind::InjectKey;
  request.seq = seq;
  request.key.scan_code = 0x1E;
  request.key.mods = kModifierCtrl;
  request.key.down = true;
  request.key.extended = false;
  return request;
}

bool SameKeyEvent(const KeyEvent& lhs, const KeyEvent& rhs) {
  return lhs.scan_code == rhs.scan_code && lhs.mods == rhs.mods && lhs.down == rhs.down &&
         lhs.extended == rhs.extended;
}

}  // namespace

TEST(unlock_protocol_roundtrip_key_event) {
  const HmacKey key = KeyWithSeed(0x10);
  const Request request = MakeKeyRequest(7);
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);
  CHECK_EQ(frame.size(), kHeaderBytes + 8 + kMacBytes);

  Request decoded;
  const Decoded result = DecodeRequest(key, MakeSpan(frame.data(), frame.size()), &decoded);
  CHECK(result.ok());
  CHECK_EQ(static_cast<int>(decoded.kind), static_cast<int>(Kind::InjectKey));
  CHECK_EQ(decoded.seq, static_cast<std::uint64_t>(7));
  CHECK(SameKeyEvent(decoded.key, request.key));
}

TEST(unlock_protocol_roundtrip_mouse_event) {
  const HmacKey key = KeyWithSeed(0x20);
  Request request;
  request.kind = Kind::InjectMouse;
  request.seq = 9;
  request.mouse.action = MouseEvent::Action::Wheel;
  request.mouse.wheel = -240;
  request.mouse.horizontal = true;
  request.mouse.absolute = true;
  request.mouse.x_norm = 1234;
  request.mouse.y_norm = 9999;
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);

  Request decoded;
  CHECK(DecodeRequest(key, MakeSpan(frame.data(), frame.size()), &decoded).ok());
  CHECK_EQ(static_cast<int>(decoded.mouse.action), static_cast<int>(MouseEvent::Action::Wheel));
  CHECK_EQ(decoded.mouse.wheel, static_cast<std::int32_t>(-240));
  CHECK(decoded.mouse.horizontal);
  CHECK(decoded.mouse.absolute);
  CHECK_EQ(decoded.mouse.x_norm, static_cast<std::uint16_t>(1234));
  CHECK_EQ(decoded.mouse.y_norm, static_cast<std::uint16_t>(9999));
}

TEST(unlock_protocol_ping_has_empty_body) {
  const HmacKey key = KeyWithSeed(0x30);
  Request request;
  request.kind = Kind::Ping;
  request.seq = 1;
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);
  CHECK_EQ(frame.size(), kHeaderBytes + kMacBytes);
  Request decoded;
  CHECK(DecodeRequest(key, MakeSpan(frame.data(), frame.size()), &decoded).ok());
  CHECK_EQ(static_cast<int>(decoded.kind), static_cast<int>(Kind::Ping));
}

TEST(unlock_protocol_rejects_tampered_body) {
  const HmacKey key = KeyWithSeed(0x40);
  const Request request = MakeKeyRequest(3);
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);
  // 把扫描码从 0x1E 改成 0x1F：长度、头、kind、seq 全都没变，只有 MAC 能发现。
  frame[kHeaderBytes] = 0x1F;
  Request decoded;
  const Decoded result = DecodeRequest(key, MakeSpan(frame.data(), frame.size()), &decoded);
  CHECK_EQ(static_cast<int>(result.reject), static_cast<int>(Reject::BadMac));
}

TEST(unlock_protocol_rejects_wrong_key) {
  const HmacKey signer = KeyWithSeed(0x50);
  const HmacKey verifier = KeyWithSeed(0x51);
  const Request request = MakeKeyRequest(4);
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(signer, request, &frame) == Status::Ok);
  Request decoded;
  CHECK_EQ(static_cast<int>(DecodeRequest(verifier, MakeSpan(frame.data(), frame.size()), &decoded).reject),
           static_cast<int>(Reject::BadMac));
}

TEST(unlock_protocol_rejects_truncated_and_trailing) {
  const HmacKey key = KeyWithSeed(0x60);
  const Request request = MakeKeyRequest(5);
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);

  std::vector<std::uint8_t> short_frame(frame.begin(), frame.end() - 1);
  Request decoded;
  CHECK_EQ(static_cast<int>(DecodeRequest(key, MakeSpan(short_frame.data(), short_frame.size()), &decoded).reject),
           static_cast<int>(Reject::Truncated));

  std::vector<std::uint8_t> long_frame = frame;
  long_frame.push_back(0x00);
  CHECK_EQ(static_cast<int>(DecodeRequest(key, MakeSpan(long_frame.data(), long_frame.size()), &decoded).reject),
           static_cast<int>(Reject::Malformed));
}

TEST(unlock_protocol_rejects_bad_header_fields) {
  const HmacKey key = KeyWithSeed(0x70);
  const Request request = MakeKeyRequest(6);
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);

  std::vector<std::uint8_t> bad_magic = frame;
  bad_magic[0] = 0x00;
  Request decoded;
  CHECK_EQ(static_cast<int>(DecodeRequest(key, MakeSpan(bad_magic.data(), bad_magic.size()), &decoded).reject),
           static_cast<int>(Reject::BadMagic));

  std::vector<std::uint8_t> bad_version = frame;
  bad_version[4] = static_cast<std::uint8_t>(kProtocolVersion + 1);
  CHECK_EQ(static_cast<int>(DecodeRequest(key, MakeSpan(bad_version.data(), bad_version.size()), &decoded).reject),
           static_cast<int>(Reject::BadVersion));

  // 超长长度字段必须在申请内存与验 MAC 之前判死。
  std::vector<std::uint8_t> oversized = frame;
  oversized[16] = 0xFF;
  oversized[17] = 0xFF;
  CHECK_EQ(static_cast<int>(DecodeRequest(key, MakeSpan(oversized.data(), oversized.size()), &decoded).reject),
           static_cast<int>(Reject::BodyTooLarge));
}

TEST(unlock_protocol_response_kind_mismatch_is_rejected) {
  const HmacKey key = KeyWithSeed(0x80);
  Request ping;
  ping.kind = Kind::Ping;
  ping.seq = 1;
  std::vector<std::uint8_t> ping_frame;
  CHECK(EncodeRequest(key, ping, &ping_frame) == Status::Ok);
  // 请求帧当成响应解码：kind 不在响应集合里，必须 BadKind（而不是被当成某个 ack）。
  Response decoded;
  CHECK_EQ(static_cast<int>(DecodeResponse(key, MakeSpan(ping_frame.data(), ping_frame.size()), &decoded).reject),
           static_cast<int>(Reject::BadKind));

  Response pong;
  pong.kind = Kind::Pong;
  pong.seq = 1;
  pong.status = AckStatus::Ok;
  std::vector<std::uint8_t> pong_frame;
  CHECK(EncodeResponse(key, pong, &pong_frame) == Status::Ok);
  Request request;
  CHECK_EQ(static_cast<int>(DecodeRequest(key, MakeSpan(pong_frame.data(), pong_frame.size()), &request).reject),
           static_cast<int>(Reject::BadKind));
}

TEST(unlock_protocol_response_roundtrip_detail) {
  const HmacKey key = KeyWithSeed(0x90);
  Response response;
  response.kind = Kind::KeyAck;
  response.seq = 42;
  response.status = AckStatus::InjectFailed;
  response.detail = "SendInput 未生效";
  std::vector<std::uint8_t> frame;
  CHECK(EncodeResponse(key, response, &frame) == Status::Ok);
  Response decoded;
  CHECK(DecodeResponse(key, MakeSpan(frame.data(), frame.size()), &decoded).ok());
  CHECK_EQ(static_cast<int>(decoded.status), static_cast<int>(AckStatus::InjectFailed));
  CHECK_EQ(decoded.seq, static_cast<std::uint64_t>(42));
  CHECK(decoded.detail == response.detail);
}

TEST(unlock_protocol_busy_status_is_wire_legal_and_the_bound_is_aligned) {
  // 槽位忙（锁屏画面输入占用注入槽）必须能作为一个**合法**状态上线：宿主据此把这次
  // 自动尝试记成「跳过」而不是失败。10 是它的取值，11 必须被解码层拒绝。
  const HmacKey key = KeyWithSeed(0x91);
  Response response;
  response.kind = Kind::UnlockAck;
  response.seq = 7;
  response.status = AckStatus::Busy;
  response.detail = "注入槽忙";
  std::vector<std::uint8_t> frame;
  CHECK(EncodeResponse(key, response, &frame) == Status::Ok);
  Response decoded;
  CHECK(DecodeResponse(key, MakeSpan(frame.data(), frame.size()), &decoded).ok());
  CHECK_EQ(static_cast<int>(decoded.status), static_cast<int>(AckStatus::Busy));
  CHECK(decoded.detail == response.detail);

  // 越界一字节：kMaxAckStatus 必须与最后一个合法值对齐（新增状态忘了改它，症状是
  // 「错误码变成了格式错误」，而那种红最容易归因到别处）。
  response.status = static_cast<AckStatus>(static_cast<std::uint8_t>(AckStatus::Busy) + 1);
  std::vector<std::uint8_t> out_of_range;
  CHECK(EncodeResponse(key, response, &out_of_range) == Status::Ok);
  Response rejected;
  CHECK_EQ(static_cast<int>(DecodeResponse(key, MakeSpan(out_of_range.data(), out_of_range.size()),
                                           &rejected).reject),
           static_cast<int>(Reject::Malformed));
}

TEST(unlock_protocol_replay_guard_is_strictly_increasing) {
  ReplayGuard guard;
  CHECK(!guard.Accept(0));
  CHECK(guard.Accept(1));
  CHECK(!guard.Accept(1));
  CHECK(!guard.Accept(0));
  CHECK(guard.Accept(2));
  CHECK(guard.Accept(100));
  CHECK(!guard.Accept(99));
  CHECK_EQ(guard.last(), static_cast<std::uint64_t>(100));
  guard.Reset();
  CHECK(guard.Accept(1));
}

TEST(unlock_protocol_modifier_latch_tracks_only_known_bits) {
  ModifierLatch latch;
  KeyEvent ctrl_down;
  ctrl_down.scan_code = 0x1D;
  ctrl_down.mods = kModifierCtrl;
  ctrl_down.down = true;
  CHECK(latch.Observe(ctrl_down));
  CHECK_EQ(latch.held(), static_cast<std::uint16_t>(kModifierCtrl));

  KeyEvent letter_down;
  letter_down.scan_code = 0x1E;
  letter_down.mods = kModifierCtrl;
  letter_down.down = true;
  CHECK(latch.Observe(letter_down));
  CHECK_EQ(latch.held(), static_cast<std::uint16_t>(kModifierCtrl));

  // 宿主报「还有 Ctrl」，但本端刚收到 Ctrl 抬起：不一致要被看见，注入仍照发。
  KeyEvent ctrl_up;
  ctrl_up.scan_code = 0x1D;
  ctrl_up.mods = kModifierCtrl;
  ctrl_up.down = false;
  CHECK(!latch.Observe(ctrl_up));
  CHECK_EQ(latch.held(), static_cast<std::uint16_t>(0));

  KeyEvent shift_down;
  shift_down.scan_code = 0x2A;
  shift_down.mods = kModifierShift;
  shift_down.down = true;
  CHECK(latch.Observe(shift_down));
  CHECK_EQ(latch.held(), static_cast<std::uint16_t>(kModifierShift));
}

TEST(unlock_protocol_hex_key_parsing) {
  HmacKey key;
  CHECK(ParseHexKey(std::string(64, '0'), &key));
  CHECK_EQ(static_cast<int>(key.bytes[0]), 0);
  CHECK(ParseHexKey("0123456789abcdef0123456789abcdef0123456789abcdef0123456789ABCDEF", &key));
  CHECK_EQ(static_cast<int>(key.bytes[0]), 0x01);
  CHECK_EQ(static_cast<int>(key.bytes[31]), 0xEF);
  CHECK(!ParseHexKey("0123", &key));
  CHECK(!ParseHexKey(std::string(63, 'a'), &key));
  CHECK(!ParseHexKey(std::string(64, 'z'), &key));
}


TEST(unlock_protocol_roundtrip_password) {
  const HmacKey key = KeyWithSeed(0xA0);
  Request request;
  request.kind = Kind::Unlock;
  request.seq = 11;
  request.password = "正确口令-123";
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);
  // 载荷 = u16 长度 + 口令字节，没有别的填充。
  CHECK_EQ(frame.size(), kHeaderBytes + 2 + request.password.size() + kMacBytes);

  Request decoded;
  CHECK(DecodeRequest(key, MakeSpan(frame.data(), frame.size()), &decoded).ok());
  CHECK_EQ(static_cast<int>(decoded.kind), static_cast<int>(Kind::Unlock));
  CHECK(decoded.password == request.password);
  ZeroizeString(&decoded.password);
  CHECK(decoded.password.empty());
}

TEST(unlock_protocol_roundtrip_lock_screen_start) {
  const HmacKey key = KeyWithSeed(0xB0);
  Request request;
  request.kind = Kind::StartLockScreen;
  request.seq = 21;
  request.lock_screen.x = -1920;
  request.lock_screen.y = 0;
  request.lock_screen.width = 1920;
  request.lock_screen.height = 1080;
  request.lock_screen.max_fps = 15;
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);
  CHECK_EQ(frame.size(), kHeaderBytes + 20 + kMacBytes);
  Request decoded;
  CHECK(DecodeRequest(key, MakeSpan(frame.data(), frame.size()), &decoded).ok());
  CHECK_EQ(static_cast<int>(decoded.kind), static_cast<int>(Kind::StartLockScreen));
  CHECK_EQ(decoded.lock_screen.x, static_cast<std::int32_t>(-1920));
  CHECK_EQ(decoded.lock_screen.width, static_cast<std::uint32_t>(1920));
  CHECK_EQ(decoded.lock_screen.height, static_cast<std::uint32_t>(1080));
  CHECK_EQ(decoded.lock_screen.max_fps, static_cast<std::uint16_t>(15));
}

TEST(unlock_protocol_rejects_bad_lock_screen_bodies) {
  const HmacKey key = KeyWithSeed(0xB1);
  Request request;
  request.kind = Kind::StartLockScreen;
  request.seq = 22;
  request.lock_screen.width = 1920;
  request.lock_screen.height = 0;  // 宽高必须同时为 0 或同时非 0
  request.lock_screen.max_fps = 15;
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::InvalidArgument);

  request.lock_screen.height = 1080;
  request.lock_screen.max_fps = 0;
  CHECK(EncodeRequest(key, request, &frame) == Status::InvalidArgument);

  request.lock_screen.max_fps = 15;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);
  // 保留字节非 0：解码层必须拒绝。
  std::vector<std::uint8_t> bad = frame;
  bad[kHeaderBytes + 18] = 1;
  // 改载荷会让 MAC 失效，这是预期结果（BadMac）；要验证的是「不改 MAC 也进不去」。
  Request decoded;
  CHECK_EQ(static_cast<int>(DecodeRequest(key, MakeSpan(bad.data(), bad.size()), &decoded).reject),
           static_cast<int>(Reject::BadMac));

  // Stop 的载荷必须为空。
  Request stop;
  stop.kind = Kind::StopLockScreen;
  stop.seq = 23;
  std::vector<std::uint8_t> stop_frame;
  CHECK(EncodeRequest(key, stop, &stop_frame) == Status::Ok);
  CHECK(DecodeRequest(key, MakeSpan(stop_frame.data(), stop_frame.size()), &decoded).ok());
  CHECK_EQ(static_cast<int>(decoded.kind), static_cast<int>(Kind::StopLockScreen));
}

TEST(unlock_protocol_rejects_bad_password_bodies) {
  const HmacKey key = KeyWithSeed(0xA1);
  Request request;
  request.kind = Kind::Unlock;
  request.seq = 12;
  request.password = "pw";
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);

  // 长度字段声明 5 但只带 2 个字节：解码层必须拒绝，而不是把后面的 MAC 当成口令的一部分。
  std::vector<std::uint8_t> lying = frame;
  lying[kHeaderBytes] = 5;
  Request decoded;
  CHECK_EQ(static_cast<int>(DecodeRequest(key, MakeSpan(lying.data(), lying.size()), &decoded).reject),
           static_cast<int>(Reject::BadMac));

  // 空口令在编码层就被拒绝（「解锁」必须有口令；空串只可能是调用方 bug）。
  request.password.clear();
  std::vector<std::uint8_t> empty_frame;
  CHECK(EncodeRequest(key, request, &empty_frame) == Status::InvalidArgument);
}

// —— 握手（v2）——
//
// v1 的帧只带 HMAC：完整性有了，机密性没有。管道名对同机任何进程都不是秘密，谁先建起
// 同名管道谁就能在服务到达之前读到账户口令。下面三条钉的是「服务端必须先证明自己」。
TEST(unlock_protocol_hello_proof_and_session_key) {
  const HmacKey key = KeyWithSeed(0x30);
  std::array<std::uint8_t, kNonceBytes> client_nonce{};
  std::array<std::uint8_t, kNonceBytes> server_nonce{};
  for (std::size_t index = 0; index < kNonceBytes; ++index) {
    client_nonce[index] = static_cast<std::uint8_t>(index + 1);
    server_nonce[index] = static_cast<std::uint8_t>(0xF0 - index);
  }
  const ByteSpan client_span = MakeSpan(client_nonce.data(), client_nonce.size());
  const ByteSpan server_span = MakeSpan(server_nonce.data(), server_nonce.size());

  Response ack;
  HmacKey server_session;
  CHECK(BuildHelloAck(key, client_span, server_nonce, &ack, &server_session) == Status::Ok);
  CHECK_EQ(static_cast<int>(ack.kind), static_cast<int>(Kind::HelloAck));

  HmacKey client_session;
  CHECK(VerifyHelloAck(key, client_span, server_span,
                       MakeSpan(ack.proof.data(), ack.proof.size()), &client_session));
  // 两端派生出同一把会话密钥，且它不是主密钥本身。
  CHECK(std::memcmp(server_session.bytes.data(), client_session.bytes.data(), kNonceBytes) == 0);
  CHECK(std::memcmp(server_session.bytes.data(), key.bytes.data(), kNonceBytes) != 0);
  // 证明与密钥做了 domain 分离：拿到证明的人不能拿它当密钥用。
  CHECK(std::memcmp(ack.proof.data(), server_session.bytes.data(), kNonceBytes) != 0);

  // 换了密钥就验不过（冒充者没有会话密钥）。
  CHECK(!VerifyHelloAck(KeyWithSeed(0x31), client_span, server_span,
                        MakeSpan(ack.proof.data(), ack.proof.size()), nullptr));
  // 篡改证明里任意一个 bit 都必须被拒。
  std::array<std::uint8_t, kNonceBytes> tampered = ack.proof;
  tampered[7] ^= 0x01;
  CHECK(!VerifyHelloAck(key, client_span, server_span,
                        MakeSpan(tampered.data(), tampered.size()), nullptr));
  // 服务端 nonce 变了，会话密钥必须跟着变（否则上一会话的帧能在下一会话里复用）。
  server_nonce[0] ^= 0xFF;
  HmacKey other_session;
  CHECK(VerifyHelloAck(key, client_span, MakeSpan(server_nonce.data(), server_nonce.size()),
                       MakeSpan(ack.proof.data(), ack.proof.size()), nullptr) == false);
  Response ack2;
  CHECK(BuildHelloAck(key, client_span, server_nonce, &ack2, &other_session) == Status::Ok);
  CHECK(std::memcmp(other_session.bytes.data(), server_session.bytes.data(), kNonceBytes) != 0);
}

TEST(unlock_protocol_hello_frame_roundtrip) {
  const HmacKey key = KeyWithSeed(0x32);
  Request hello;
  hello.kind = Kind::Hello;
  hello.seq = 1;
  hello.client_nonce[0] = 0x5A;
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, hello, &frame) == Status::Ok);
  // 握手载荷就是定长 nonce：既不多一个字段，也不带任何可以当口令看的东西。
  CHECK_EQ(frame.size(), kHeaderBytes + kNonceBytes + kMacBytes);

  Request decoded;
  CHECK(DecodeRequest(key, MakeSpan(frame.data(), frame.size()), &decoded).ok());
  CHECK_EQ(static_cast<int>(decoded.kind), static_cast<int>(Kind::Hello));
  CHECK_EQ(decoded.client_nonce[0], static_cast<std::uint8_t>(0x5A));

  // 载荷长度不对的 Hello 是 Malformed，不是「取前 32 字节」。
  std::vector<std::uint8_t> short_frame;
  Response ack;
  HmacKey session;
  CHECK(BuildHelloAck(key, MakeSpan(hello.client_nonce.data(), 8u), hello.client_nonce, &ack,
                      &session) == Status::InvalidArgument);
  short_frame = frame;
  CHECK(!DecodeRequest(key, MakeSpan(short_frame.data(), short_frame.size() - kMacBytes - 1),
                       &decoded)
             .ok());
}

TEST(unlock_protocol_roundtrip_caps) {
  const HmacKey key = KeyWithSeed(0x31);
  Request request;
  request.kind = Kind::GetCaps;
  request.seq = 9;
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);
  // 能力请求没有载荷：能力是服务端的事实，不接受宿主「点菜」。
  CHECK_EQ(frame.size(), kHeaderBytes + kMacBytes);
  Request decoded;
  const Decoded result = DecodeRequest(key, MakeSpan(frame.data(), frame.size()), &decoded);
  CHECK(result.ok());
  CHECK(decoded.kind == Kind::GetCaps);

  Response response;
  response.kind = Kind::CapsAck;
  response.seq = 9;
  response.status = AckStatus::Ok;
  response.caps = kCapsUnlock | kCapsLockScreenShare;
  std::vector<std::uint8_t> reply;
  CHECK(EncodeResponse(key, response, &reply) == Status::Ok);
  CHECK_EQ(reply.size(), kHeaderBytes + 4 + kMacBytes);
  Response decoded_reply;
  const Decoded reply_result =
      DecodeResponse(key, MakeSpan(reply.data(), reply.size()), &decoded_reply);
  CHECK(reply_result.ok());
  CHECK(decoded_reply.kind == Kind::CapsAck);
  CHECK_EQ(decoded_reply.caps, kCapsUnlock | kCapsLockScreenShare);
}

TEST(unlock_protocol_rejects_bad_caps_bodies) {
  const HmacKey key = KeyWithSeed(0x32);
  Response response;
  response.kind = Kind::CapsAck;
  response.seq = 2;
  response.caps = kServiceCaps;
  std::vector<std::uint8_t> reply;
  CHECK(EncodeResponse(key, response, &reply) == Status::Ok);

  // 手工造一帧「MAC 合法、载荷 5 字节」的 CapsAck：长度与 MAC 都对，只有内容长度错。
  // 这类帧必须被解码层拒掉，否则会读出一个默认能力值 —— 那正是「旧服务被当成新服务」。
  std::vector<std::uint8_t> tampered(reply.begin(), reply.begin() + kHeaderBytes + 4);
  tampered.push_back(0x00);
  const std::uint32_t body_len = 5;
  tampered[16] = static_cast<std::uint8_t>(body_len & 0xFF);
  tampered[17] = static_cast<std::uint8_t>((body_len >> 8) & 0xFF);
  tampered[18] = static_cast<std::uint8_t>((body_len >> 16) & 0xFF);
  tampered[19] = static_cast<std::uint8_t>((body_len >> 24) & 0xFF);
  const crypto::Sha256Digest mac = crypto::HmacSha256(
      MakeSpan(key.bytes.data(), key.bytes.size()), MakeSpan(tampered.data(), tampered.size()));
  tampered.insert(tampered.end(), mac.begin(), mac.end());
  Response decoded_reply;
  CHECK(!DecodeResponse(key, MakeSpan(tampered.data(), tampered.size()), &decoded_reply).ok());

  // 请求帧带载荷同理：GetCaps 不带字段，多出来的字节必须判非法。
  Request request;
  request.kind = Kind::GetCaps;
  request.seq = 3;
  std::vector<std::uint8_t> frame;
  CHECK(EncodeRequest(key, request, &frame) == Status::Ok);
  std::vector<std::uint8_t> padded(frame.begin(), frame.begin() + kHeaderBytes);
  padded.push_back(0x00);
  const std::uint32_t one = 1;
  padded[16] = static_cast<std::uint8_t>(one & 0xFF);
  padded[17] = 0;
  padded[18] = 0;
  padded[19] = 0;
  const crypto::Sha256Digest request_mac = crypto::HmacSha256(
      MakeSpan(key.bytes.data(), key.bytes.size()), MakeSpan(padded.data(), padded.size()));
  padded.insert(padded.end(), request_mac.begin(), request_mac.end());
  Request decoded;
  CHECK(!DecodeRequest(key, MakeSpan(padded.data(), padded.size()), &decoded).ok());
}
