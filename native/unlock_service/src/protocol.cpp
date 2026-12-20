// 管道消息编解码与完整性校验（纯逻辑，MinGW/MSVC 同一份）。
//
// 所有字段都按小端显式写出：本机 IPC 不依赖结构体内存布局（结构体对齐是编译器的自由，
// 两端一个是 MinGW 一个是 MSVC 时更是如此）。保留位必须为零，否则判 Malformed ——
// 这样「谁把结构体加了个字段」会在解码处立刻暴露，而不是静默读错位置。

#include "nycdesk/unlock/protocol.hpp"

#include <algorithm>
#include <cstring>

#include "nycdesk/crypto/sha2.hpp"

namespace nycdesk {
namespace unlock {
namespace {

constexpr std::size_t kKeyEventBody = 8;
// 动作1 + 键1 + 标志1 + 保留1 + x2 + y2 + 滚轮4 = 12 字节（不留对齐填充：
// 结构体内存布局不是协议，显式逐字段写才是）。
constexpr std::size_t kMouseEventBody = 12;
constexpr std::size_t kAckPrefix = 2;

void PushU16(std::vector<std::uint8_t>* out, std::uint16_t value) {
  out->push_back(static_cast<std::uint8_t>(value & 0xFF));
  out->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}

void PushU32(std::vector<std::uint8_t>* out, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    out->push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
  }
}

void PushU64(std::vector<std::uint8_t>* out, std::uint64_t value) {
  for (int shift = 0; shift < 64; shift += 8) {
    out->push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
  }
}

std::uint16_t ReadU16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t ReadU32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t ReadU64(const std::uint8_t* p) {
  std::uint64_t value = 0;
  for (int index = 7; index >= 0; --index) {
    value = (value << 8) | p[index];
  }
  return value;
}

bool IsRequestKind(Kind kind) {
  return kind == Kind::Ping || kind == Kind::InjectKey || kind == Kind::InjectMouse ||
         kind == Kind::Unlock || kind == Kind::Hello || kind == Kind::StartLockScreen ||
         kind == Kind::StopLockScreen || kind == Kind::GetCaps;
}

bool IsResponseKind(Kind kind) {
  return kind == Kind::Pong || kind == Kind::KeyAck || kind == Kind::MouseAck ||
         kind == Kind::UnlockAck || kind == Kind::HelloAck || kind == Kind::LockScreenAck ||
         kind == Kind::CapsAck;
}

// 把「头 + 载荷 + MAC」拼成一帧。载荷内容由调用方先写进 scratch。
Status Seal(const HmacKey& key, Kind kind, std::uint64_t seq, ByteSpan body,
            std::vector<std::uint8_t>* out) {
  if (out == nullptr || body.size > kMaxBodyBytes) {
    return Status::InvalidArgument;
  }
  std::vector<std::uint8_t> frame;
  frame.reserve(kHeaderBytes + body.size + kMacBytes);
  PushU32(&frame, kMagic);
  frame.push_back(kProtocolVersion);
  frame.push_back(static_cast<std::uint8_t>(kind));
  PushU16(&frame, 0);
  PushU64(&frame, seq);
  PushU32(&frame, static_cast<std::uint32_t>(body.size));
  if (body.size > 0) {
    frame.insert(frame.end(), body.data, body.data + body.size);
  }
  const crypto::Sha256Digest mac = crypto::HmacSha256(MakeSpan(key.bytes.data(), key.bytes.size()),
                                                      MakeSpan(frame.data(), frame.size()));
  frame.insert(frame.end(), mac.begin(), mac.end());
  out->swap(frame);
  return Status::Ok;
}

struct ParsedFrame {
  Reject reject{Reject::None};
  Kind kind{Kind::Ping};
  std::uint64_t seq{0};
  ByteSpan body;
};

// 解头 + 验 MAC。载荷内容由调用方按 kind 继续校验（两层分开，是为了让「哪些检查在
// 验 MAC 之后」这件事一眼可见：**先认身份，再信内容**）。
ParsedFrame OpenFrame(const HmacKey& key, ByteSpan frame) {
  ParsedFrame parsed;
  if (frame.size < kHeaderBytes + kMacBytes) {
    parsed.reject = Reject::Truncated;
    return parsed;
  }
  const std::uint8_t* head = frame.data;
  if (ReadU32(head) != kMagic) {
    parsed.reject = Reject::BadMagic;
    return parsed;
  }
  if (head[4] != kProtocolVersion) {
    parsed.reject = Reject::BadVersion;
    return parsed;
  }
  const std::uint32_t body_len = ReadU32(head + 16);
  if (body_len > kMaxBodyBytes) {
    parsed.reject = Reject::BodyTooLarge;
    return parsed;
  }
  const std::size_t expected = kHeaderBytes + body_len + kMacBytes;
  if (frame.size != expected) {
    parsed.reject = frame.size < expected ? Reject::Truncated : Reject::Malformed;
    return parsed;
  }
  const std::size_t signed_bytes = kHeaderBytes + body_len;
  const crypto::Sha256Digest mac =
      crypto::HmacSha256(MakeSpan(key.bytes.data(), key.bytes.size()), MakeSpan(frame.data, signed_bytes));
  crypto::Sha256Digest presented{};
  std::memcpy(presented.data(), frame.data + signed_bytes, kMacBytes);
  if (!crypto::ConstantTimeEqual(MakeSpan(mac.data(), mac.size()),
                                 MakeSpan(presented.data(), presented.size()))) {
    parsed.reject = Reject::BadMac;
    return parsed;
  }
  parsed.kind = static_cast<Kind>(head[5]);
  parsed.seq = ReadU64(head + 8);
  parsed.body = MakeSpan(frame.data + kHeaderBytes, body_len);
  return parsed;
}

bool EncodeKeyBody(const KeyEvent& key, std::vector<std::uint8_t>* body) {
  if ((key.mods & static_cast<std::uint16_t>(~kModifierKnownMask)) != 0) {
    return false;
  }
  PushU16(body, key.scan_code);
  PushU16(body, key.mods);
  body->push_back(static_cast<std::uint8_t>((key.down ? 0x01 : 0x00) | (key.extended ? 0x02 : 0x00)));
  body->push_back(0);
  PushU16(body, 0);
  return true;
}

bool DecodeKeyBody(ByteSpan body, KeyEvent* key) {
  if (body.size != kKeyEventBody || body.data[7] != 0 || (body.data[3] & 0xFC) != 0 ||
      body.data[5] != 0) {
    return false;
  }
  key->scan_code = ReadU16(body.data);
  key->mods = ReadU16(body.data + 2);
  if ((key->mods & static_cast<std::uint16_t>(~kModifierKnownMask)) != 0) {
    return false;
  }
  key->down = (body.data[4] & 0x01) != 0;
  key->extended = (body.data[4] & 0x02) != 0;
  return true;
}

bool EncodeMouseBody(const MouseEvent& mouse, std::vector<std::uint8_t>* body) {
  if (mouse.x_norm > 10000 || mouse.y_norm > 10000 || mouse.button > 4) {
    return false;
  }
  std::uint8_t flags = 0;
  if (mouse.down) flags |= 0x01;
  if (mouse.absolute) flags |= 0x02;
  if (mouse.horizontal) flags |= 0x04;
  body->push_back(static_cast<std::uint8_t>(mouse.action));
  body->push_back(mouse.button);
  body->push_back(flags);
  body->push_back(0);
  PushU16(body, mouse.x_norm);
  PushU16(body, mouse.y_norm);
  PushU32(body, static_cast<std::uint32_t>(mouse.wheel));
  return true;
}

bool DecodeMouseBody(ByteSpan body, MouseEvent* mouse) {
  if (body.size != kMouseEventBody || body.data[3] != 0 || (body.data[2] & 0xF8) != 0) {
    return false;
  }
  const std::uint8_t action = body.data[0];
  if (action < 1 || action > 3 || body.data[1] > 4) {
    return false;
  }
  mouse->action = static_cast<MouseEvent::Action>(action);
  mouse->button = body.data[1];
  mouse->down = (body.data[2] & 0x01) != 0;
  mouse->absolute = (body.data[2] & 0x02) != 0;
  mouse->horizontal = (body.data[2] & 0x04) != 0;
  mouse->x_norm = ReadU16(body.data + 4);
  mouse->y_norm = ReadU16(body.data + 6);
  if (mouse->x_norm > 10000 || mouse->y_norm > 10000) {
    return false;
  }
  mouse->wheel = static_cast<std::int32_t>(ReadU32(body.data + 8));
  return true;
}

bool EncodeLockScreenStartBody(const LockScreenStart& start, std::vector<std::uint8_t>* body) {
  if (start.max_fps == 0 || start.max_fps > 60 || start.width > 16384 || start.height > 16384) {
    return false;
  }
  if ((start.width == 0) != (start.height == 0)) {
    return false;
  }
  PushU32(body, static_cast<std::uint32_t>(start.x));
  PushU32(body, static_cast<std::uint32_t>(start.y));
  PushU32(body, start.width);
  PushU32(body, start.height);
  PushU16(body, start.max_fps);
  PushU16(body, 0);
  return true;
}

bool DecodeLockScreenStartBody(ByteSpan body, LockScreenStart* start) {
  if (body.size != 20 || body.data[18] != 0 || body.data[19] != 0) {
    return false;
  }
  start->x = static_cast<std::int32_t>(ReadU32(body.data));
  start->y = static_cast<std::int32_t>(ReadU32(body.data + 4));
  start->width = ReadU32(body.data + 8);
  start->height = ReadU32(body.data + 12);
  start->max_fps = ReadU16(body.data + 16);
  return start->max_fps >= 1 && start->max_fps <= 60 && start->width <= 16384 &&
         start->height <= 16384 && ((start->width == 0) == (start->height == 0));
}

// 口令体：u16 长度 + UTF-8 字节。长度是显式的而不是靠「剩下的都是口令」：
// 解码层要能在不猜的前提下判断「这条帧里到底有没有多余字节」。
bool EncodePasswordBody(const std::string& password, std::vector<std::uint8_t>* body) {
  if (password.empty() || password.size() > kMaxPasswordBytes) {
    return false;
  }
  PushU16(body, static_cast<std::uint16_t>(password.size()));
  body->insert(body->end(), password.begin(), password.end());
  return true;
}

bool DecodePasswordBody(ByteSpan body, std::string* password) {
  if (body.size < 2) {
    return false;
  }
  const std::size_t length = ReadU16(body.data);
  if (length == 0 || length > kMaxPasswordBytes || body.size != 2 + length) {
    return false;
  }
  password->assign(reinterpret_cast<const char*>(body.data + 2), length);
  return true;
}

}  // namespace

void Zeroize(void* data, std::size_t size) noexcept {
  if (data == nullptr || size == 0) {
    return;
  }
  // volatile 指针：让每一次写都必须发生（std::fill/PageZero 都可能被优化掉）。
  volatile std::uint8_t* bytes = static_cast<volatile std::uint8_t*>(data);
  while (size-- > 0) {
    *bytes++ = 0;
  }
}

void ZeroizeString(std::string* value) noexcept {
  if (value == nullptr || value->empty()) {
    return;
  }
  Zeroize(value->data(), value->size());
  value->clear();
  value->shrink_to_fit();
}

bool ParseHexKey(std::string_view hex, HmacKey* out) {
  if (out == nullptr || hex.size() != 64) {
    return false;
  }
  HmacKey parsed;
  for (std::size_t index = 0; index < 32; ++index) {
    int value = 0;
    for (int half = 0; half < 2; ++half) {
      const char c = hex[index * 2 + static_cast<std::size_t>(half)];
      int digit = -1;
      if (c >= '0' && c <= '9') {
        digit = c - '0';
      } else if (c >= 'a' && c <= 'f') {
        digit = c - 'a' + 10;
      } else if (c >= 'A' && c <= 'F') {
        digit = c - 'A' + 10;
      }
      if (digit < 0) {
        return false;
      }
      value = value * 16 + digit;
    }
    parsed.bytes[index] = static_cast<std::uint8_t>(value);
  }
  *out = parsed;
  return true;
}

Status EncodeRequest(const HmacKey& key, const Request& request, std::vector<std::uint8_t>* out) {
  if (out == nullptr || !IsRequestKind(request.kind) || request.seq == 0) {
    return Status::InvalidArgument;
  }
  std::vector<std::uint8_t> body;
  if (request.kind == Kind::InjectKey) {
    if (!EncodeKeyBody(request.key, &body)) return Status::InvalidArgument;
  } else if (request.kind == Kind::InjectMouse) {
    if (!EncodeMouseBody(request.mouse, &body)) return Status::InvalidArgument;
  } else if (request.kind == Kind::Unlock) {
    if (!EncodePasswordBody(request.password, &body)) return Status::InvalidArgument;
  } else if (request.kind == Kind::Hello) {
    body.assign(request.client_nonce.begin(), request.client_nonce.end());
  } else if (request.kind == Kind::StartLockScreen) {
    if (!EncodeLockScreenStartBody(request.lock_screen, &body)) return Status::InvalidArgument;
  } else if (request.kind == Kind::GetCaps) {
    // 请求没有载荷：能力是服务端的事实，不接受宿主「点菜」。
    body.clear();
  }
  return Seal(key, request.kind, request.seq, MakeSpan(body.data(), body.size()), out);
}

Status EncodeResponse(const HmacKey& key, const Response& response, std::vector<std::uint8_t>* out) {
  if (out == nullptr || !IsResponseKind(response.kind) || response.detail.size() > kMaxDetailBytes) {
    return Status::InvalidArgument;
  }
  std::vector<std::uint8_t> body;
  if (response.kind == Kind::HelloAck) {
    // 握手应答不带状态/文案：它的载荷就是两个 nonce 大小的定长字段，任何可变长字段
    // 都会让「证明」与「诊断信息」混在一起，而前者是安全边界上的东西。
    body.insert(body.end(), response.server_nonce.begin(), response.server_nonce.end());
    body.insert(body.end(), response.proof.begin(), response.proof.end());
  } else if (response.kind == Kind::CapsAck) {
    // 能力应答同样不带文案：它是给机器判定的，写成字符串只会多一份要解析的格式。
    PushU32(&body, response.caps);
  } else {
    body.push_back(static_cast<std::uint8_t>(response.status));
    body.push_back(static_cast<std::uint8_t>(response.detail.size()));
    body.insert(body.end(), response.detail.begin(), response.detail.end());
  }
  return Seal(key, response.kind, response.seq, MakeSpan(body.data(), body.size()), out);
}

Decoded DecodeRequest(const HmacKey& key, ByteSpan frame, Request* out) {
  const ParsedFrame parsed = OpenFrame(key, frame);
  if (parsed.reject != Reject::None) {
    return Decoded{parsed.reject};
  }
  if (out == nullptr) {
    return Decoded{Reject::Malformed};
  }
  Request request;
  request.kind = parsed.kind;
  request.seq = parsed.seq;
  if (request.seq == 0) {
    return Decoded{Reject::Malformed};
  }
  switch (parsed.kind) {
    case Kind::Ping:
      if (!IsEmpty(parsed.body)) return Decoded{Reject::Malformed};
      break;
    case Kind::InjectKey:
      if (!DecodeKeyBody(parsed.body, &request.key)) return Decoded{Reject::Malformed};
      break;
    case Kind::InjectMouse:
      if (!DecodeMouseBody(parsed.body, &request.mouse)) return Decoded{Reject::Malformed};
      break;
    case Kind::Unlock:
      if (!DecodePasswordBody(parsed.body, &request.password)) {
        ZeroizeString(&request.password);
        return Decoded{Reject::Malformed};
      }
      break;
    case Kind::Hello:
      if (parsed.body.size != kNonceBytes) return Decoded{Reject::Malformed};
      std::copy(parsed.body.data, parsed.body.data + kNonceBytes, request.client_nonce.begin());
      break;
    case Kind::StartLockScreen:
      if (!DecodeLockScreenStartBody(parsed.body, &request.lock_screen)) {
        return Decoded{Reject::Malformed};
      }
      break;
    case Kind::StopLockScreen:
      if (!IsEmpty(parsed.body)) return Decoded{Reject::Malformed};
      break;
    case Kind::GetCaps:
      if (!IsEmpty(parsed.body)) return Decoded{Reject::Malformed};
      break;
    default:
      return Decoded{Reject::BadKind};
  }
  *out = request;
  return Decoded{};
}

Decoded DecodeResponse(const HmacKey& key, ByteSpan frame, Response* out) {
  const ParsedFrame parsed = OpenFrame(key, frame);
  if (parsed.reject != Reject::None) {
    return Decoded{parsed.reject};
  }
  if (out == nullptr || !IsResponseKind(parsed.kind)) {
    return Decoded{Reject::BadKind};
  }
  Response response;
  response.kind = parsed.kind;
  response.seq = parsed.seq;
  if (parsed.kind == Kind::HelloAck) {
    if (parsed.body.size != kNonceBytes * 2) {
      return Decoded{Reject::Malformed};
    }
    std::copy(parsed.body.data, parsed.body.data + kNonceBytes, response.server_nonce.begin());
    std::copy(parsed.body.data + kNonceBytes, parsed.body.data + kNonceBytes * 2,
              response.proof.begin());
    *out = response;
    return Decoded{};
  }
  if (parsed.kind == Kind::CapsAck) {
    if (parsed.body.size != 4) {
      return Decoded{Reject::Malformed};
    }
    response.caps = ReadU32(parsed.body.data);
    *out = response;
    return Decoded{};
  }
  if (parsed.body.size < kAckPrefix) {
    return Decoded{Reject::Malformed};
  }
  const std::uint8_t status = parsed.body.data[0];
  const std::size_t detail_len = parsed.body.data[1];
  if (status > kMaxAckStatus ||
      detail_len > kMaxDetailBytes || parsed.body.size != kAckPrefix + detail_len) {
    return Decoded{Reject::Malformed};
  }
  response.status = static_cast<AckStatus>(status);
  response.detail.assign(reinterpret_cast<const char*>(parsed.body.data + kAckPrefix), detail_len);
  *out = response;
  return Decoded{};
}

// 握手用的两个 domain 分离标签。证明与密钥都由「密钥 + 两个 nonce」派生，但输入带不同
// 前缀：证明拿出去对端验，验过之后用的密钥是另一条派生，两者不可互换。
constexpr std::string_view kHelloProofLabel = "NYCDesk-unlock-hello-v2";
constexpr std::string_view kHelloSessionLabel = "NYCDesk-unlock-session-v2";

crypto::Sha256Digest DeriveHello(const HmacKey& key, std::string_view label, ByteSpan client_nonce,
                                ByteSpan server_nonce) {
  std::vector<std::uint8_t> input(label.begin(), label.end());
  input.insert(input.end(), client_nonce.data, client_nonce.data + client_nonce.size);
  input.insert(input.end(), server_nonce.data, server_nonce.data + server_nonce.size);
  return crypto::HmacSha256(MakeSpan(key.bytes.data(), key.bytes.size()),
                            MakeSpan(input.data(), input.size()));
}

Status BuildHelloAck(const HmacKey& key, ByteSpan client_nonce,
                     const std::array<std::uint8_t, kNonceBytes>& server_nonce,
                     Response* response, HmacKey* session_key) {
  if (response == nullptr || session_key == nullptr || client_nonce.data == nullptr ||
      client_nonce.size != kNonceBytes) {
    return Status::InvalidArgument;
  }
  const ByteSpan server = MakeSpan(server_nonce.data(), server_nonce.size());
  const crypto::Sha256Digest proof = DeriveHello(key, kHelloProofLabel, client_nonce, server);
  const crypto::Sha256Digest session = DeriveHello(key, kHelloSessionLabel, client_nonce, server);
  response->kind = Kind::HelloAck;
  response->status = AckStatus::Ok;
  response->server_nonce = server_nonce;
  std::copy(proof.begin(), proof.end(), response->proof.begin());
  std::copy(session.begin(), session.end(), session_key->bytes.begin());
  return Status::Ok;
}

bool VerifyHelloAck(const HmacKey& key, ByteSpan client_nonce, ByteSpan server_nonce,
                    ByteSpan proof, HmacKey* session_key) {
  if (client_nonce.data == nullptr || server_nonce.data == nullptr || proof.data == nullptr ||
      client_nonce.size != kNonceBytes || server_nonce.size != kNonceBytes ||
      proof.size != kNonceBytes) {
    return false;
  }
  const crypto::Sha256Digest expected = DeriveHello(key, kHelloProofLabel, client_nonce, server_nonce);
  if (!crypto::ConstantTimeEqual(MakeSpan(expected.data(), expected.size()),
                                 MakeSpan(proof.data, proof.size))) {
    return false;
  }
  if (session_key != nullptr) {
    const crypto::Sha256Digest session =
        DeriveHello(key, kHelloSessionLabel, client_nonce, server_nonce);
    std::copy(session.begin(), session.end(), session_key->bytes.begin());
  }
  return true;
}

bool ReplayGuard::Accept(std::uint64_t seq) noexcept {  if (seq <= last_) {
    return false;
  }
  last_ = seq;
  return true;
}

namespace {

// 修饰键扫描码 → mods 位。左右两份同属一个位：协议只表达「Ctrl 按着」，不表达按的哪一个，
// 这与 session.input 的 modifiers 语义一致。
std::uint16_t ModifierBitFor(std::uint16_t scan_code) noexcept {
  switch (scan_code) {
    case 0x1D:
      return kModifierCtrl;
    case 0x2A:
    case 0x36:
      return kModifierShift;
    case 0x38:
      return kModifierAlt;
    case 0x5B:
    case 0x5C:
      return kModifierMeta;
    default:
      return 0;
  }
}

}  // namespace

bool ModifierLatch::Observe(const KeyEvent& event) noexcept {
  const std::uint16_t bit = ModifierBitFor(event.scan_code);
  if (bit != 0) {
    if (event.down) {
      held_ = static_cast<std::uint16_t>(held_ | bit);
    } else {
      held_ = static_cast<std::uint16_t>(held_ & static_cast<std::uint16_t>(~bit));
    }
  }
  return (event.mods & kModifierKnownMask) == held_;
}

}  // namespace unlock
}  // namespace nycdesk
