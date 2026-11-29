// 管道消息格式单测：编解码往返、篡改、错 key、截断、超长、重放、修饰键状态。
//
// 这些用例的共同前提：**先把「谁在说话」验掉，再信内容**。所以每一条都以「正常往返」
// 为基线，再只改一个字节，断言拒绝的位置与原因都对得上（原因分不清时，现场只能靠猜）。

#include <cstdint>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/crypto/sha2.hpp"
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
