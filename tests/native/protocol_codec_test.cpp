// 协议编解码单测：消息 round-trip + 反例（缺必填、未知枚举、数值越界、未知键）。
//
// 编解码代码本身由 protocol/codegen 生成（protocol_codec_gen.hpp），这个文件只验证**行为**。
// 关键纪律：这里绝不手写第二份消息结构 —— 断言里出现的字段名都来自生成物的结构体成员。

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// 被控端 register 候选地址的纯决策逻辑：无需改 CMake 即可纳入既有 protocol_codec 套件。
#include "../../native/host/lan_address.hpp"
#include "mini_test.hpp"
#include "check_text.hpp"
#include "nycdesk/errors_gen.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"

#ifndef NYCDESK_FIXTURE_DIR
#error "NYCDESK_FIXTURE_DIR 未定义：native/CMakeLists.txt 必须把 tests/contract/fixtures 传进来"
#endif

namespace {

using nycdesk::Status;
using nycdesk::protocol::DecodeMessage;
using nycdesk::protocol::EncodeMessage;
using nycdesk::protocol::Message;
using nycdesk::protocol::MsgID;

using nycdesk::test_support::CheckText;

// 编码 -> 解码 -> 再编码，两次编码必须字节相同（幂等），且解出来的类型必须是 T。
template <typename T>
void CheckRoundTrip(MsgID id, const T& value, const char* label) {
  CHECK_EQ(static_cast<int>(T::kMessageId), static_cast<int>(id));
  const std::string first = EncodeMessage(Message{value});
  Message parsed;
  const Status status = DecodeMessage(id, first, &parsed);
  if (!nycdesk::IsOk(status)) {
    std::fprintf(stdout, "  (%s: 解码失败 status=%s，JSON=%s)\n", label,
                 nycdesk::StatusName(status), first.c_str());
  }
  CHECK(nycdesk::IsOk(status));
  if (!nycdesk::IsOk(status)) {
    return;
  }
  CHECK(std::get_if<T>(&parsed) != nullptr);
  CheckText(EncodeMessage(parsed), first, label);
}

std::string ReadFixture(const char* name) {
  const std::string path = std::string(NYCDESK_FIXTURE_DIR) + "/" + name;
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    std::fprintf(stdout, "  (读不到 fixture: %s)\n", path.c_str());
    return std::string();
  }
  std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
  return text;
}

}  // namespace

TEST(protocol_codec_roundtrip_core_messages) {
  using namespace nycdesk::protocol;

  Hello hello;
  hello.version = 1;
  hello.platform = Platform::Windows;
  hello.capabilities = {"h264", "clipboard"};
  hello.device_name = "desk-a";
  hello.device_id = "dev-1";
  CheckRoundTrip(MsgID::Hello, hello, "Hello");

  AuthChallenge challenge;
  challenge.method = "pake";
  challenge.salt = {0x01, 0x02, 0xFF};
  challenge.iterations = 100000;
  challenge.nonce = {0xDE, 0xAD};
  CheckRoundTrip(MsgID::AuthChallenge, challenge, "AuthChallenge");

  AuthResponse response;
  response.device_id = "dev-1";
  response.proof = {0xAB, 0xCD};
  response.version = 1;
  CheckRoundTrip(MsgID::AuthResponse, response, "AuthResponse");

  Start start;
  start.session_id = "s-1";
  start.role = Role::Client;
  start.profile = ProfileId::Cad;
  start.display_id = 2;
  start.width = 1920;
  start.height = 1080;
  CheckRoundTrip(MsgID::Start, start, "Start");

  // schema_rev 10：屏表随 START 走（host → client）。多屏下这是**直连**主控端唯一能
  // 拿到屏表的通道，所以编解码必须逐字段往返，包括负坐标副屏与 DPI 缩放。
  Start start_screens;
  start_screens.session_id = "s-2";
  start_screens.role = Role::Host;
  start_screens.profile = ProfileId::Office;
  start_screens.cursor_baked = true;
  start_screens.displays = {
      Display{1u, 0, 0, 1920u, 1080u, 1.0f},
      Display{2u, -1920, 0, 2560u, 1440u, 1.25f},
  };
  CheckRoundTrip(MsgID::Start, start_screens, "Start");
  {
    const std::string wire = EncodeStart(start_screens);
    Start decoded{};
    CHECK(DecodeStartEx(wire, &decoded) == Status::Ok);
    CHECK_EQ(decoded.displays.size(), static_cast<std::size_t>(2));
    CHECK_EQ(decoded.displays[1].id, static_cast<std::uint32_t>(2));
    CHECK_EQ(decoded.displays[1].x, -1920);
    CHECK_EQ(decoded.displays[1].width, static_cast<std::uint32_t>(2560));
    CHECK_NEAR(decoded.displays[1].scale, 1.25, 1e-6);
    CHECK(decoded.cursor_baked);
  }
  // 老被控端（rev 9 及以前）不发 displays：解码必须成功且屏表为空 = 单屏。
  {
    Start legacy{};
    CHECK(DecodeStart("{\"session_id\":\"s-3\",\"role\":\"Host\",\"profile\":\"Office\"}", &legacy));
    CHECK(legacy.displays.empty());
  }

  Config config;
  config.profile = ProfileId::Office;
  config.max_width = 1920;
  config.max_height = 1080;
  config.fps = 30;
  config.bitrate_kbps = 12000;
  config.codec = Codec::H264;
  config.chroma = Chroma::Yuv444;
  config.input_mode = InputMode::Absolute;
  config.use_udp = true;
  config.keyframe_interval = 60;
  CheckRoundTrip(MsgID::Config, config, "Config");

  Input input;
  input.kind = InputKind::MouseButton;
  input.seq = 7;
  input.x = -100;
  input.y = 200;
  input.dx = -3;
  input.dy = 4;
  input.button = MouseButton::Right;
  input.down = true;
  input.wheel = -120;
  input.scan_code = 0x014B;
  input.modifiers = 0x0002;
  input.display_id = 1;
  CheckRoundTrip(MsgID::Input, input, "Input");

  KeyframeRequest keyframe;
  keyframe.reason = KeyframeReason::Nack;
  keyframe.frame_id = 12345;
  CheckRoundTrip(MsgID::KeyframeRequest, keyframe, "KeyframeRequest");

  Stats stats;
  stats.fps = 30;
  stats.bitrate_kbps = 8000;
  stats.rtt_ms = 12;
  stats.frame_gap_p95_ms = 45;
  stats.dropped_frames = 2;
  stats.ladder_level = 3;
  stats.black_frames = 1;
  stats.misses = 0;
  CheckRoundTrip(MsgID::Stats, stats, "Stats");

  Bye bye;
  bye.code = "NORMAL";
  bye.reason = "user closed";
  CheckRoundTrip(MsgID::Bye, bye, "Bye");

  Error error_message;
  error_message.code = "AUTH_FAILED";
  error_message.message = "bad code";
  error_message.retry_after_ms = 0;
  error_message.fatal = true;
  CheckRoundTrip(MsgID::Error, error_message, "Error");

  SignalingRegister register_message;
  register_message.device_id = "dev-1";
  register_message.pub_key = {0x10, 0x20, 0x30};
  Candidate candidate;
  candidate.addr = "192.168.1.10";
  candidate.port = 24800;
  candidate.priority = 100;
  candidate.proto = "udp";
  candidate.kind = "host";
  register_message.candidates = {candidate};
  register_message.capabilities = {"h264"};
  register_message.profile = "office";
  CheckRoundTrip(MsgID::SignalingRegister, register_message, "SignalingRegister");

  SignalingLookup lookup;
  lookup.code = "123456";
  lookup.requester_addr = "10.0.0.2";
  CheckRoundTrip(MsgID::SignalingLookup, lookup, "SignalingLookup");

  SignalingConnect connect;
  connect.session_id = "s-1";
  connect.device_id = "dev-1";
  connect.remote_addr = "10.0.0.2:5000";
  CheckRoundTrip(MsgID::SignalingConnect, connect, "SignalingConnect");

  SignalingCandidate signaling_candidate;
  signaling_candidate.session_id = "s-1";
  signaling_candidate.addr = "192.168.1.10";
  signaling_candidate.port = 24800;
  signaling_candidate.proto = "tcp";
  signaling_candidate.kind = "srflx";
  signaling_candidate.priority = 7;
  CheckRoundTrip(MsgID::SignalingCandidate, signaling_candidate, "SignalingCandidate");

  SignalingRelay relay;
  relay.session_id = "s-1";
  relay.addr = "relay.example.com";
  relay.port = 3478;
  relay.token = "t-abc";
  relay.expires_at_ms = 1700000000000ULL;
  CheckRoundTrip(MsgID::SignalingRelay, relay, "SignalingRelay");

  SignalingPing ping;
  ping.nonce = 18446744073709551615ULL;
  ping.sent_at_ms = 1700000000000ULL;
  CheckRoundTrip(MsgID::SignalingPing, ping, "SignalingPing");

  SignalingError signaling_error;
  signaling_error.code = "RATE_LIMITED";
  signaling_error.message = "slow down";
  signaling_error.retry_after_ms = 500;
  CheckRoundTrip(MsgID::SignalingError, signaling_error, "SignalingError");

  SignalingRegisterReply register_reply;
  register_reply.device_id = "dev-1";
  // schema_rev 19 删掉了 pair_code：服务端不再下发配对码，expires_at_ms 恒为 0。
  register_reply.expires_at_ms = 0;
  CheckRoundTrip(MsgID::SignalingRegisterReply, register_reply, "SignalingRegisterReply");

  SignalingLookupReply lookup_reply;
  lookup_reply.device.device_id = "dev-1";
  lookup_reply.device.pub_key = {0x01};
  lookup_reply.device.profile = "cad";
  lookup_reply.device.capabilities = {"h264", "clipboard"};
  lookup_reply.candidates = {candidate};
  lookup_reply.expires_at_ms = 1700000600000ULL;
  CheckRoundTrip(MsgID::SignalingLookupReply, lookup_reply, "SignalingLookupReply");

  SignalingConnectReply connect_reply;
  connect_reply.session_id = "s-1";
  connect_reply.device_id = "dev-1";
  CheckRoundTrip(MsgID::SignalingConnectReply, connect_reply, "SignalingConnectReply");

  SignalingCandidateReply candidate_reply;
  candidate_reply.session_id = "s-1";
  CheckRoundTrip(MsgID::SignalingCandidateReply, candidate_reply, "SignalingCandidateReply");

  SignalingPingReply ping_reply;
  ping_reply.nonce = 42424242ULL;
  ping_reply.sent_at_ms = 1700000000000ULL;
  ping_reply.server_at_ms = 1700000000005ULL;
  CheckRoundTrip(MsgID::SignalingPingReply, ping_reply, "SignalingPingReply");
}

// session.text（id=12）与 session.input_stats（id=13）的编解码。
//
// 为什么必须补这两个：上面那个 roundtrip 用例（`protocol_codec_roundtrip_core_messages`，
// 当年叫「all_23_messages」）从加 session.text 起就没再覆盖新消息——名字声称覆盖全部，实际漏了两条。
// 漏掉的后果不是测试少一条，而是「文本/统计通道的字段名拼错」这类错误
// 只能靠端到端跑真进程才发现。
TEST(protocol_codec_roundtrip_text_and_input_stats) {
  using namespace nycdesk::protocol;

  Text text;
  text.text = "你好，NYCDesk";
  text.seq = 7;
  text.replace_len = 2;
  CheckRoundTrip(MsgID::Text, text, "Text");

  // replace_len 省略时必须能解成 0（纯追加）。
  //
  // 这是**跨端兼容性**的真问题：生成器写 EncodeText 时无条件输出 replace_len，
  // 而 Android 手写的 `Msg.text` 刻意「非 0 才写」（保持线上形态精简）。
  // 两种形态都必须被 DecodeText 接受，否则 Android 主控端发的每条纯追加文本
  // 都会被 host 拒收。schema 里 replace_len 是可选字段，可选就真的得能缺。
  Text omitted{};
  CHECK(DecodeText(R"({"text":"abc","seq":8})", &omitted));
  CHECK_EQ(omitted.replace_len, 0U);
  CHECK_EQ(omitted.text, std::string("abc"));

  InputStats stats;
  stats.applied = 1;
  stats.dropped_stale = 2;
  stats.rejected = 3;
  stats.delivery_errors = 4;
  stats.text_applied = 5;
  stats.text_rejected = 6;
  stats.release_all_count = 7;
  CheckRoundTrip(MsgID::InputStats, stats, "InputStats");

  // 诊断消息的全部字段都可缺省：缺字段等价于「该计数未知/为 0」。
  // 这是刻意设计——强制 required 会让未来加新计数时旧发送方直接失联。
  InputStats empty_stats;
  const std::string empty_encoded = EncodeInputStats(empty_stats);
  InputStats decoded{};
  CHECK(DecodeInputStats(empty_encoded, &decoded));
  CHECK_EQ(decoded.applied, 0ULL);
  CHECK_EQ(decoded.release_all_count, 0ULL);
}

// session.input_stats 的**判别**（不是解码）：P0-8① 的守门用例。
//
// 会话层是裸 JSON、没有消息 id，消费方只能按字段形状分流。这里的四条输入就是
// 线上真的会同时出现的那四种，任何一条判错都会让整条输入回显通道消失或让统计
// 通道失效：
//   * session.input（带 kind）  → 必须走输入
//   * session.bye               → 必须走 bye
//   * {}                        → 既不是输入也不是统计
//   * 真 input_stats            → 必须走统计
TEST(protocol_codec_input_stats_discriminator) {
  using namespace nycdesk::protocol;

  // ① 真统计：命中。
  InputStats stats;
  stats.applied = 1;
  stats.rejected = 2;
  CHECK(LooksLikeInputStats(EncodeInputStats(stats)));

  // 字段可缺省是刻意的（诊断消息缺字段 = 未知/0），只发一个键也必须认。
  CHECK(LooksLikeInputStats(R"({"rejected":5})"));

  // ② session.input：带 kind，绝不能被当成统计——否则输入回显整条消失。
  nycdesk::protocol::Input input;
  input.kind = nycdesk::protocol::InputKind::Key;
  input.seq = 1;
  input.scan_code = 0x1E;
  input.down = true;
  const std::string input_json = EncodeInput(input);
  CHECK(!LooksLikeInputStats(input_json));

  // ③ session.bye 与 ④ {}：都不是统计。
  Bye bye;
  bye.code = "done";
  bye.reason = "peer finished";
  const std::string bye_json = EncodeBye(bye);
  CHECK(!LooksLikeInputStats(bye_json));
  CHECK(!LooksLikeInputStats("{}"));
  CHECK(!LooksLikeInputStats("not json at all"));

  // 反证「解码成功」为什么不能当判据：生成解码器对 bye 与 {} 都会返回成功
  // （所有字段可选，只要 IsObject() 就过）。这就是 P0-8① 的机制，留在这里
  // 防止有人以后把判别退化成一次 DecodeInputStats 调用。
  InputStats swallowed{};
  CHECK(DecodeInputStats(input_json, &swallowed));  // ← 输入回显就是被这一条吞掉的
  CHECK(DecodeInputStats(bye_json, &swallowed));
  CHECK(DecodeInputStats("{}", &swallowed));
}

// 整族判别的**unlock 分支**：`IsSessionControlJson` 已经把 schema_rev 14 的 unlock 族
// 算进整族（lock_screen/privacy_screen/lock_state 那几条由上面那条用例覆盖），但没有任何
// 用例走过这一支 —— 少一个 `||` 时仍然全绿，而线上 `unlock_service_state` 是被控端主动
// 推给主控端的，漏判的表现和 2026-11-29 那次 lock_state 一模一样：回声会话被判成
// 「回声无法解码」提前失败，而错 pin 那条用例还是绿的。
TEST(protocol_codec_session_control_covers_unlock_family) {
  using namespace nycdesk::protocol;

  Unlock unlock{};
  unlock.seq = 3;
  unlock.password = "123456";
  CHECK(LooksLikeSessionControl(EncodeUnlock(unlock)));

  UnlockAck unlock_ack{};
  unlock_ack.seq = 3;
  unlock_ack.ok = true;
  CHECK(LooksLikeSessionControl(EncodeUnlockAck(unlock_ack)));

  UnlockServiceGet service_get{};
  service_get.seq = 4;
  CHECK(LooksLikeSessionControl(EncodeUnlockServiceGet(service_get)));

  UnlockServiceSet service_set{};
  service_set.seq = 5;
  service_set.enabled = true;
  CHECK(LooksLikeSessionControl(EncodeUnlockServiceSet(service_set)));

  UnlockServiceState service_state{};
  service_state.seq = 6;
  service_state.running = true;
  service_state.available = true;
  CHECK(LooksLikeSessionControl(EncodeUnlockServiceState(service_state)));

  // 有 action 但取值不在枚举里：不是控制族（ParseControlAction 失败），
  // 也不能被当成已知消息静默吃掉。
  CHECK(!LooksLikeSessionControl(R"({"action":"NotARealAction","seq":7})"));
}

// 光标通道（schema_rev 26，NYCD-201）：三条消息的编解码 + 判别。
//
// 为什么判别要单独测：线上没有 id，`session.cursor` 与 `session.cursor_shape_request`
// 共用 `shape_id`。判错的后果很具体 —— request（只有一个键）会被读成一条"位置 (0,0) 的
// cursor"，主控端的指针会跳到屏幕左上角，而这条消息每秒只来一次，用户看到的是"指针偶尔
// 自己蹦一下"。
TEST(protocol_codec_cursor_family_roundtrip_and_dispatch) {
  using namespace nycdesk::protocol;

  Cursor cursor;
  cursor.seq = 42;
  cursor.visible = true;
  cursor.x_norm = 1234;
  cursor.y_norm = 9876;
  cursor.shape_id = 0xDEADBEEFu;
  cursor.pts_us = 123456789ull;
  cursor.transform_version = 3;
  cursor.display_id = 2;
  CheckRoundTrip(MsgID::Cursor, cursor, "Cursor");
  {
    const std::string wire = EncodeCursor(cursor);
    nycdesk::json::Value root;
    CHECK(nycdesk::IsOk(nycdesk::json::Parse(wire, &root)));
    CHECK(nycdesk::protocol::IsCursorJson(root));
    CHECK(!nycdesk::protocol::IsCursorShapeJson(root));
    CHECK(!nycdesk::protocol::IsCursorShapeRequestJson(root));
    CHECK(!nycdesk::protocol::IsByeJson(root));
    // seq 是唯一必填键：缺了必须拒收（一条没有序号的 cursor 会让"丢旧值"失去依据）。
    Cursor missing_seq{};
    CHECK(!DecodeCursor(R"({"visible":true,"x_norm":1,"y_norm":2})", &missing_seq));
    // 越界（>10000）不在这里夹：归一化是被控端的责任，客户端按收到的值画，坏值由验收对比抓。
  }

  CursorShape shape;
  shape.shape_id = 7;
  shape.width = 2;
  shape.height = 1;
  shape.hotspot_x = -1;
  shape.hotspot_y = 3;
  shape.pixels = {0x10, 0x20, 0x30, 0xFF, 0x40, 0x50, 0x60, 0x00};
  CheckRoundTrip(MsgID::CursorShape, shape, "CursorShape");
  {
    const std::string wire = EncodeCursorShape(shape);
    nycdesk::json::Value root;
    CHECK(nycdesk::IsOk(nycdesk::json::Parse(wire, &root)));
    CHECK(nycdesk::protocol::IsCursorShapeJson(root));
    // 位图必须是 base64（与 file_chunk.data 同一套 bytes 口径）：客户端按 base64 解。
    CursorShape decoded{};
    CHECK(DecodeCursorShape(wire, &decoded));
    CHECK(decoded.pixels == shape.pixels);
    CHECK_EQ(decoded.hotspot_x, -1);
  }

  CursorShapeRequest request;
  request.shape_id = 0xDEADBEEFu;
  CheckRoundTrip(MsgID::CursorShapeRequest, request, "CursorShapeRequest");
  {
    const std::string wire = EncodeCursorShapeRequest(request);
    nycdesk::json::Value root;
    CHECK(nycdesk::IsOk(nycdesk::json::Parse(wire, &root)));
    CHECK(nycdesk::protocol::IsCursorShapeRequestJson(root));
    CHECK(!nycdesk::protocol::IsCursorJson(root));
    // 协商信号：shape_id = 0 必须能编解码（客户端用它声明"我支持光标通道"）。
    CursorShapeRequest announce{};
    announce.shape_id = 0;
    CursorShapeRequest parsed{};
    CHECK(DecodeCursorShapeRequest(EncodeCursorShapeRequest(announce), &parsed));
    CHECK_EQ(parsed.shape_id, static_cast<std::uint32_t>(0));
    CHECK(!DecodeCursorShapeRequest(R"({"shape_id":"x"})", &parsed));
  }
}

TEST(protocol_codec_input_field_by_field) {
  // round-trip 幂等只能证明「编解码互逆」，不能证明「每个字段都真的传了」：
  // 编码器若整个丢掉 x，两次编码照样相同。所以这里逐字段对拍。
  nycdesk::protocol::Input source;
  source.kind = nycdesk::protocol::InputKind::Key;
  source.seq = 4294967295U;
  source.x = -1920;
  source.y = 1080;
  source.dx = -1;
  source.dy = 1;
  source.button = nycdesk::protocol::MouseButton::X2;
  source.down = true;
  source.wheel = 240;
  source.scan_code = 0x014B;
  source.modifiers = 0x000F;
  source.display_id = 7;

  const std::string text = nycdesk::protocol::EncodeInput(source);
  nycdesk::protocol::Input parsed;
  CHECK(nycdesk::protocol::DecodeInput(text, &parsed));
  CHECK_EQ(static_cast<int>(parsed.kind), static_cast<int>(source.kind));
  CHECK_EQ(parsed.seq, source.seq);
  CHECK_EQ(parsed.x, source.x);
  CHECK_EQ(parsed.y, source.y);
  CHECK_EQ(parsed.dx, source.dx);
  CHECK_EQ(parsed.dy, source.dy);
  CHECK_EQ(static_cast<int>(parsed.button), static_cast<int>(source.button));
  CHECK_EQ(parsed.down, source.down);
  CHECK_EQ(parsed.wheel, source.wheel);
  CHECK_EQ(parsed.scan_code, source.scan_code);
  CHECK_EQ(parsed.modifiers, source.modifiers);
  CHECK_EQ(parsed.display_id, source.display_id);
  std::fprintf(stdout, "  (input JSON=%s)\n", text.c_str());
}

TEST(protocol_codec_input_scan_code_extended_is_exact) {
  // docs/contracts.md §4：scan_code 低字节是 Set 1 扫描码，bit8（kScancodeExtendedBit）= E0 前缀。
  // Left = 0x4B | 0x0100 = 0x014B，**不是** 0xE04B（E0 是前缀字节，契约里折叠成一位标志）。
  // u16 不能当 char 用：0x014B 与 0x004B 是**两个不同**的键。
  nycdesk::protocol::Input left;
  left.kind = nycdesk::protocol::InputKind::Key;
  left.seq = 1;
  left.scan_code = 0x014B;
  const std::string text = nycdesk::protocol::EncodeInput(left);
  const std::string expected = "{\"kind\":\"Key\",\"seq\":1,\"x_norm\":0,\"y_norm\":0,\"x\":0,\"y\":0,\"dx\":0,\"dy\":0,"
                               "\"button\":\"None\",\"down\":false,\"wheel\":0,\"hwheel\":0,"
                               "\"scan_code\":331,\"modifiers\":0,\"display_id\":0}";
  CheckText(text, expected, "scan_code=0x014B 编码为 331");

  nycdesk::protocol::Input parsed;
  CHECK(nycdesk::protocol::DecodeInput(text, &parsed));
  CHECK_EQ(parsed.scan_code, static_cast<std::uint16_t>(0x014B));
  CHECK((parsed.scan_code & nycdesk::protocol::kScancodeExtendedBit) != 0);
  CHECK_EQ(static_cast<std::uint8_t>(parsed.scan_code & 0xFFU), static_cast<std::uint8_t>(0x4B));

  // 同一个低字节、不同扩展位 -> 两个不同的键，不能混
  nycdesk::protocol::Input plain;
  plain.kind = nycdesk::protocol::InputKind::Key;
  plain.seq = 1;
  plain.scan_code = 0x004B;
  CHECK(nycdesk::protocol::EncodeInput(plain) != text);

  // u16 保真（P1-2 必测项）：0xE04B 这类"高位很满"的值也必须原样往返，
  // 不能被当成 char 截断。注意它在**当前约定下不是有效的 Left**（见上），
  // 这里只验证编解码不丢位，不代表语义合法（合法性由 P1-6 的 input_pipeline 校验）。
  nycdesk::protocol::Input wide;
  wide.kind = nycdesk::protocol::InputKind::Key;
  wide.seq = 2;
  wide.scan_code = 0xE04B;
  nycdesk::protocol::Input wide_parsed;
  CHECK(nycdesk::protocol::DecodeInput(nycdesk::protocol::EncodeInput(wide), &wide_parsed));
  CHECK_EQ(wide_parsed.scan_code, static_cast<std::uint16_t>(0xE04B));
}

TEST(protocol_codec_input_required_missing_fails) {
  nycdesk::protocol::Input parsed;
  Message message;
  // 空对象：缺 kind / seq
  CHECK_EQ(DecodeMessage(MsgID::Input, "{}", &message), Status::InvalidArgument);
  // 只缺 seq
  CHECK_EQ(DecodeMessage(MsgID::Input, R"({"kind":"Key"})", &message), Status::InvalidArgument);
  // 只缺 kind
  CHECK_EQ(DecodeMessage(MsgID::Input, R"({"seq":1})", &message), Status::InvalidArgument);
  // 两个都有 -> 通过（其余字段可选）
  CHECK(nycdesk::IsOk(DecodeMessage(MsgID::Input, R"({"kind":"Key","seq":1})", &message)));
  // 必填字段为 null -> 失败
  CHECK_EQ(DecodeMessage(MsgID::Input, R"({"kind":null,"seq":1})", &message), Status::InvalidArgument);
  // 必填字段类型错
  CHECK_EQ(DecodeMessage(MsgID::Input, R"({"kind":5,"seq":1})", &message), Status::InvalidArgument);
  (void)parsed;
}

TEST(protocol_codec_input_unknown_enum_fails) {
  // 未知枚举值必须拒收，不能静默取 0（0 = MouseMove，会让「按了个不认识的键」变成「鼠标移动」）。
  Message message;
  CHECK_EQ(DecodeMessage(MsgID::Input, R"({"kind":"Bogus","seq":1})", &message), Status::InvalidArgument);
  CHECK_EQ(DecodeMessage(MsgID::Input, R"({"kind":"key","seq":1})", &message), Status::InvalidArgument);
  CHECK_EQ(DecodeMessage(MsgID::Input, R"({"kind":"Key","seq":1,"button":"Thumb"})", &message),
           Status::InvalidArgument);
  CHECK(nycdesk::IsOk(DecodeMessage(MsgID::Input, R"({"kind":"Key","seq":1,"button":"X1"})", &message)));
}

TEST(protocol_codec_input_unknown_key_is_ignored) {
  // 向前兼容：对端加了新字段不能让老端拒收。
  Message message;
  CHECK(nycdesk::IsOk(
      DecodeMessage(MsgID::Input, R"({"kind":"Key","seq":1,"future_field":{"a":[1,2]}})", &message)));
  const auto* parsed = std::get_if<nycdesk::protocol::Input>(&message);
  CHECK(parsed != nullptr);
  CHECK(parsed != nullptr && parsed->seq == 1);
}

TEST(protocol_codec_input_number_overflow_fails) {
  Message message;
  // seq 是 u32：2147483648 可以，4294967296 越界
  CHECK(nycdesk::IsOk(DecodeMessage(MsgID::Input, R"({"kind":"Key","seq":4294967295})", &message)));
  CHECK_EQ(DecodeMessage(MsgID::Input, R"({"kind":"Key","seq":4294967296})", &message), Status::InvalidArgument);
  // 负数不能进 u32
  CHECK_EQ(DecodeMessage(MsgID::Input, R"({"kind":"Key","seq":-1})", &message), Status::InvalidArgument);
  // wheel 是 i16：32767 可以，32768 越界
  CHECK(nycdesk::IsOk(DecodeMessage(MsgID::Input, R"({"kind":"Key","seq":1,"wheel":32767})", &message)));
  CHECK_EQ(DecodeMessage(MsgID::Input, R"({"kind":"Key","seq":1,"wheel":32768})", &message),
           Status::InvalidArgument);
  // 小数不能进整数字段
  CHECK_EQ(DecodeMessage(MsgID::Input, R"({"kind":"Key","seq":1.5})", &message), Status::InvalidArgument);
  // 布尔不能进数字
  CHECK_EQ(DecodeMessage(MsgID::Input, R"({"kind":"Key","seq":true})", &message), Status::InvalidArgument);
}

TEST(protocol_codec_optional_empty_string_is_omitted) {
  // 与 Go 的 `json:",omitempty"` 同口径：可选空字符串不出键（省带宽），缺键解码回默认值。
  nycdesk::protocol::Hello hello;
  hello.version = 1;
  hello.platform = nycdesk::protocol::Platform::Linux;
  const std::string text = nycdesk::protocol::EncodeHello(hello);
  CheckText(text, R"({"version":1,"platform":"Linux","capabilities":[]})", "可选空串不输出");

  nycdesk::protocol::Hello parsed;
  CHECK(nycdesk::protocol::DecodeHello(text, &parsed));
  CHECK(parsed.device_name.empty());
  CHECK(parsed.device_id.empty());

  // 非空则必须输出
  hello.device_name = "pc";
  CheckText(nycdesk::protocol::EncodeHello(hello), R"({"version":1,"platform":"Linux","capabilities":[],"device_name":"pc"})",
            "可选非空串必须输出");

  // 标量 0/false 不得被省略（x = 0 是合法坐标，不能和「没这个键」混为一谈）
  nycdesk::protocol::Input input;
  input.kind = nycdesk::protocol::InputKind::MouseMove;
  CHECK(nycdesk::protocol::EncodeInput(input).find("\"x\":0") != std::string::npos);
  CHECK(nycdesk::protocol::EncodeInput(input).find("\"down\":false") != std::string::npos);
}

TEST(protocol_codec_required_empty_string_fails) {
  // model.required_fields 的判据：required 的 string / bytes / list 不得为空。
  Message message;
  CHECK_EQ(DecodeMessage(MsgID::SignalingRegister, R"({"device_id":"","pub_key":"AA=="})", &message),
           Status::InvalidArgument);
  CHECK(nycdesk::IsOk(DecodeMessage(MsgID::SignalingRegister, R"({"device_id":"d","pub_key":"AA=="})", &message)));
  // pub_key 是必填 bytes：空 base64（""）解出 0 字节 -> 必须失败
  CHECK_EQ(DecodeMessage(MsgID::SignalingRegister, R"({"device_id":"d","pub_key":""})", &message),
           Status::InvalidArgument);
  // 必填 string 不得为空（rev 19 之后 register_reply 里只剩 device_id 一个必填字段；
  // pair_code 已从协议删除，不能再拿它当夹具）。
  CHECK_EQ(DecodeMessage(MsgID::SignalingRegisterReply, R"({"device_id":""})", &message),
           Status::InvalidArgument);
}

TEST(protocol_codec_bytes_are_base64) {
  nycdesk::protocol::AuthChallenge challenge;
  challenge.method = "pake";
  challenge.iterations = 4096;
  challenge.salt = {0x00, 0x01, 0x02, 0xFB};
  challenge.nonce = {0xFF};
  const std::string text = nycdesk::protocol::EncodeAuthChallenge(challenge);
  std::fprintf(stdout, "  (auth_challenge JSON=%s)\n", text.c_str());
  CHECK(text.find("\"salt\":\"AAEC+w==\"") != std::string::npos);
  CHECK(text.find("\"nonce\":\"/w==\"") != std::string::npos);

  nycdesk::protocol::AuthChallenge parsed;
  CHECK(nycdesk::protocol::DecodeAuthChallenge(text, &parsed));
  CHECK(parsed.salt == challenge.salt);
  CHECK(parsed.nonce == challenge.nonce);

  // 非法 base64 必须拒收
  Message message;
  CHECK_EQ(DecodeMessage(MsgID::AuthChallenge, R"({"method":"pake","salt":"!!!","iterations":4096})", &message),
           Status::InvalidArgument);
  // 参数顺序无关（JSON 对象无序）
  CHECK(nycdesk::IsOk(
      DecodeMessage(MsgID::AuthChallenge, R"({"iterations":4096,"salt":"AA==","method":"pake"})", &message)));
}

TEST(protocol_codec_nested_struct_and_list) {
  // lookup_reply 含结构体字段 + 结构体数组，是嵌套最深的一条。
  const std::string text =
      R"({"device":{"device_id":"dev-1","pub_key":"AQ==","profile":"cad","capabilities":["h264"]},)"
      R"("candidates":[{"addr":"10.0.0.1","port":24800,"priority":9,"proto":"udp","kind":"host"},)"
      R"({"addr":"10.0.0.2","port":24801}],"expires_at_ms":1700000600000})";
  Message message;
  const Status status = DecodeMessage(MsgID::SignalingLookupReply, text, &message);
  if (!nycdesk::IsOk(status)) {
    std::fprintf(stdout, "  (lookup_reply 解码失败)\n");
  }
  CHECK(nycdesk::IsOk(status));
  const auto* parsed = std::get_if<nycdesk::protocol::SignalingLookupReply>(&message);
  CHECK(parsed != nullptr);
  if (parsed == nullptr) {
    return;
  }
  CHECK_EQ(parsed->device.device_id, std::string("dev-1"));
  CHECK_EQ(parsed->device.pub_key.size(), static_cast<std::size_t>(1));
  CHECK_EQ(parsed->device.capabilities.size(), static_cast<std::size_t>(1));
  CHECK_EQ(parsed->candidates.size(), static_cast<std::size_t>(2));
  CHECK_EQ(parsed->candidates[1].addr, std::string("10.0.0.2"));
  CHECK_EQ(parsed->candidates[1].port, static_cast<std::uint16_t>(24801));
  CHECK_EQ(parsed->expires_at_ms, static_cast<std::uint64_t>(1700000600000ULL));

  // 结构体字段类型不符（给字符串）必须拒收
  CHECK_EQ(DecodeMessage(MsgID::SignalingLookupReply, R"({"device":"dev-1"})", &message), Status::InvalidArgument);
  // 数组元素不是对象
  CHECK_EQ(DecodeMessage(MsgID::SignalingLookupReply, R"({"candidates":[1]})", &message), Status::InvalidArgument);
  // 数组元素缺必填 addr
  CHECK_EQ(DecodeMessage(MsgID::SignalingLookupReply, R"({"candidates":[{"port":1}]})", &message),
           Status::InvalidArgument);
  // `device` 是 required 结构体：null 不是合法 DeviceInfo，必须拒收
  // （"optional 字段为 null 按缺省处理" 只适用于 optional 字段；这里没有 optional 结构体字段）
  CHECK_EQ(DecodeMessage(MsgID::SignalingLookupReply, R"({"device":null})", &message), Status::InvalidArgument);
  // 缺 device 键同样必须拒收（S-13：required 结构体键存在性）
  CHECK_EQ(DecodeMessage(MsgID::SignalingLookupReply, R"({"candidates":[]})", &message), Status::InvalidArgument);
}

TEST(protocol_codec_rejects_bad_envelope) {
  Message message;
  // 未知 MsgID
  CHECK_EQ(DecodeMessage(static_cast<MsgID>(999), "{}", &message), Status::InvalidArgument);
  // 消息体不是对象
  CHECK_EQ(DecodeMessage(MsgID::Hello, "[]", &message), Status::InvalidArgument);
  CHECK_EQ(DecodeMessage(MsgID::Hello, "\"str\"", &message), Status::InvalidArgument);
  // 语法错误
  CHECK_EQ(DecodeMessage(MsgID::Hello, "{\"version\":", &message), Status::InvalidArgument);
  // out 为空
  CHECK_EQ(DecodeMessage(MsgID::Hello, "{}", nullptr), Status::InvalidArgument);
  // 无必填字段的消息，空对象是合法的
  CHECK(nycdesk::IsOk(DecodeMessage(MsgID::Stats, "{}", &message)));
  CHECK(nycdesk::IsOk(DecodeMessage(MsgID::Bye, "{}", &message)));
}

TEST(protocol_codec_fixture_files_match) {
  // tests/contract/fixtures 是**三端共用**的样本（P1-10 会把同一批文件喂给 Go / Dart）。
  // 这里只保证 C++ 侧能按同一份样本解出预期字段，且再编码后仍能解回来。
  struct FixtureCase {
    const char* file;
    MsgID id;
    const char* label;
  };
  const FixtureCase cases[] = {
      {"hello.json", MsgID::Hello, "hello"},
      {"input_scan_code_left.json", MsgID::Input, "input_scan_code_left"},
      {"register.json", MsgID::SignalingRegister, "register"},
      {"lookup_reply.json", MsgID::SignalingLookupReply, "lookup_reply"},
      {"ping_reply.json", MsgID::SignalingPingReply, "ping_reply"},
  };
  for (const FixtureCase& item : cases) {
    const std::string text = ReadFixture(item.file);
    if (text.empty()) {
      std::fprintf(stdout, "  (fixture 为空或读不到: %s)\n", item.file);
    }
    CHECK(!text.empty());
    if (text.empty()) {
      continue;
    }
    Message message;
    const Status status = DecodeMessage(item.id, text, &message);
    if (!nycdesk::IsOk(status)) {
      std::fprintf(stdout, "  (fixture %s 解码失败)\n", item.label);
    }
    CHECK(nycdesk::IsOk(status));
    if (!nycdesk::IsOk(status)) {
      continue;
    }
    // 再编码 -> 再解码，字段必须仍然成立（样板文件不许出现"能读不能写"的形态）
    const std::string reencoded = EncodeMessage(message);
    Message again;
    CHECK(nycdesk::IsOk(DecodeMessage(item.id, reencoded, &again)));
  }

  // 逐条断言关键字段（样板文件的内容是契约的一部分）
  const std::string scan = ReadFixture("input_scan_code_left.json");
  Message message;
  if (nycdesk::IsOk(DecodeMessage(MsgID::Input, scan, &message))) {
    const auto* parsed = std::get_if<nycdesk::protocol::Input>(&message);
    CHECK(parsed != nullptr && parsed->kind == nycdesk::protocol::InputKind::Key);
    CHECK(parsed != nullptr && parsed->scan_code == static_cast<std::uint16_t>(0x014B));
    CHECK(parsed != nullptr && parsed->down);
  } else {
    CHECK(false);
  }
}

// ---- R-05：wire 契约夹具（Kotlin 与 native 共用的同一份事实）----
//
// 夹具由 protocol/codegen/emit_wire.py 产出：每条消息的 required 键集、只含必填键的最小
// 合法实例、缺最后那个必填键的反例。Kotlin 用例断言自己构造的 JSON 是 required 的超集；
// 这里把**同一份** valid 喂进 Decode<Msg>Ex、把 missing 断言为 InvalidArgument。
// 两端谁少一个键都会红——这正是 #79（六条写请求漏 ok）当时没有的检查。
namespace {

std::string ReadPath(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    return std::string();
  }
  return std::string((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
}

std::vector<std::filesystem::path> ListFixtureFiles(const std::filesystem::path& dir) {
  std::vector<std::filesystem::path> files;
  if (!std::filesystem::is_directory(dir)) {
    return files;
  }
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".json") {
      files.push_back(entry.path());
    }
  }
  std::sort(files.begin(), files.end());
  return files;
}

struct WireFixture {
  std::uint32_t msg_id = 0;
  std::vector<std::string> required;
  std::string valid;
  std::string empty_valid;
  std::string missing;
};

bool LoadWireFixture(const std::filesystem::path& path, WireFixture* out) {
  nycdesk::json::Value doc;
  if (!nycdesk::IsOk(nycdesk::json::Parse(ReadPath(path), &doc))) {
    return false;
  }
  const nycdesk::json::Value* id = doc.Find("msg_id");
  const nycdesk::json::Value* required = doc.Find("required");
  const nycdesk::json::Value* valid = doc.Find("valid");
  if (id == nullptr || required == nullptr || valid == nullptr) {
    return false;
  }
  if (!id->AsU32(&out->msg_id) || !required->IsArray() || !valid->IsObject()) {
    return false;
  }
  out->required.clear();
  for (std::size_t index = 0; index < required->size(); ++index) {
    const nycdesk::json::Value* element = nullptr;
    std::string_view text;
    if (!required->TryAt(index, &element) || element == nullptr || !element->AsString(&text)) {
      return false;
    }
    out->required.emplace_back(text);
  }
  out->valid = nycdesk::json::Write(*valid);
  const nycdesk::json::Value* empty_valid = doc.Find("empty_valid");
  out->empty_valid =
      (empty_valid == nullptr || empty_valid->IsNull()) ? std::string() : nycdesk::json::Write(*empty_valid);
  const nycdesk::json::Value* missing = doc.Find("missing");
  out->missing = (missing == nullptr || missing->IsNull()) ? std::string() : nycdesk::json::Write(*missing);
  return true;
}

}  // namespace

TEST(protocol_codec_wire_fixtures) {
  const std::filesystem::path dir = std::filesystem::path(NYCDESK_FIXTURE_DIR) / "kotlin";
  const std::vector<std::filesystem::path> files = ListFixtureFiles(dir);
  // 夹具是生成物：目录缺失说明没跑 gen.py，不许把「没测」当成绿。
  CHECK(!files.empty());
  for (const auto& file : files) {
    WireFixture fixture;
    if (!LoadWireFixture(file, &fixture)) {
      std::fprintf(stdout, "  (夹具 %s 头字段不全)\n", file.filename().string().c_str());
    }
    CHECK(LoadWireFixture(file, &fixture));
    if (!LoadWireFixture(file, &fixture)) {
      continue;
    }
    Message message;
    const Status status = DecodeMessage(static_cast<MsgID>(fixture.msg_id), fixture.valid, &message);
    if (!nycdesk::IsOk(status)) {
      std::fprintf(stdout, "  (%s 的最小合法实例解码失败 status=%s，JSON=%s)\n",
                   file.filename().string().c_str(), nycdesk::StatusName(status), fixture.valid.c_str());
    }
    CHECK(nycdesk::IsOk(status));
    if (nycdesk::IsOk(status)) {
      // 输出侧同样不许少键：C++ 编码器写出来的对象必须带全部 required 键。
      nycdesk::json::Value encoded;
      CHECK(nycdesk::IsOk(nycdesk::json::Parse(EncodeMessage(message), &encoded)));
      for (const std::string& key : fixture.required) {
        if (encoded.Find(key) == nullptr) {
          std::fprintf(stdout, "  (%s 编码结果缺必填键 %s)\n", file.filename().string().c_str(), key.c_str());
        }
        CHECK(encoded.Find(key) != nullptr);
      }
    }
    if (!fixture.empty_valid.empty()) {
      // allow_empty 列表的空表合法实例（schema_rev 35）：解码必须成功，编码仍须写出该键与空数组。
      Message empty_message;
      const Status empty_status =
          DecodeMessage(static_cast<MsgID>(fixture.msg_id), fixture.empty_valid, &empty_message);
      if (!nycdesk::IsOk(empty_status)) {
        std::fprintf(stdout, "  (%s 的空表合法实例解码失败 status=%s，JSON=%s)\n",
                     file.filename().string().c_str(), nycdesk::StatusName(empty_status),
                     fixture.empty_valid.c_str());
      }
      CHECK(nycdesk::IsOk(empty_status));
      if (nycdesk::IsOk(empty_status)) {
        nycdesk::json::Value source;
        nycdesk::json::Value encoded;
        const bool parsed_source = nycdesk::IsOk(nycdesk::json::Parse(fixture.empty_valid, &source));
        const bool parsed_encoded =
            parsed_source && nycdesk::IsOk(nycdesk::json::Parse(EncodeMessage(empty_message), &encoded));
        CHECK(parsed_source);
        CHECK(parsed_encoded);
        if (parsed_source && parsed_encoded) {
          for (const std::string& key : fixture.required) {
            const nycdesk::json::Value* before = source.Find(key);
            const nycdesk::json::Value* after = encoded.Find(key);
            CHECK(after != nullptr);
            if (before != nullptr && before->IsArray() && before->size() == 0 && after != nullptr) {
              CHECK(after->IsArray() && after->size() == 0);
            }
          }
        }
      }
    }
    if (!fixture.missing.empty()) {
      Message rejected;
      CHECK_EQ(DecodeMessage(static_cast<MsgID>(fixture.msg_id), fixture.missing, &rejected), Status::InvalidArgument);
    }
  }
}

TEST(protocol_codec_required_empty_lists_and_optional_mode) {
  using namespace nycdesk::protocol;
  Message message;

  // schema_rev 35：failures=[] / formats=[] 是合法消息（复制全成功 / 剪贴板为空），不得判非空。
  CHECK(nycdesk::IsOk(DecodeMessage(
      MsgID::FileCopyDone,
      R"({"copy_id":"c-1","ok":true,"partial":false,"entries_done":0,"entries_total":0,"bytes_done":0,"bytes_total":0,"failures":[]})",
      &message)));
  const auto* done = std::get_if<FileCopyDone>(&message);
  CHECK(done != nullptr && done->failures.empty());
  CHECK(nycdesk::IsOk(DecodeMessage(MsgID::Clipboard, R"({"seq":1,"formats":[]})", &message)));
  const auto* notice = std::get_if<Clipboard>(&message);
  CHECK(notice != nullptr && notice->formats.empty());
  // allow_empty 放宽的是值而不是键：键缺失仍然 InvalidArgument。
  CHECK_EQ(DecodeMessage(
               MsgID::FileCopyDone,
               R"({"copy_id":"c-1","ok":true,"partial":false,"entries_done":0,"entries_total":0,"bytes_done":0,"bytes_total":0})",
               &message),
           Status::InvalidArgument);
  CHECK_EQ(DecodeMessage(MsgID::Clipboard, R"({"seq":1})", &message), Status::InvalidArgument);

  // file_move.mode 在请求里可省略（缺省 Rename）；出现时仍必须是合法枚举值。
  CHECK(nycdesk::IsOk(
      DecodeMessage(MsgID::FileMove, R"({"from":"a","to":"b","reply":false,"ok":false})", &message)));
  const auto* move = std::get_if<FileMove>(&message);
  CHECK(move != nullptr && move->mode == FileMoveMode::Rename);
  CHECK(nycdesk::IsOk(DecodeMessage(
      MsgID::FileMove, R"({"from":"a","to":"b","reply":true,"ok":true,"mode":"CopyDelete"})", &message)));
  const auto* copied = std::get_if<FileMove>(&message);
  CHECK(copied != nullptr && copied->mode == FileMoveMode::CopyDelete);
  CHECK_EQ(DecodeMessage(MsgID::FileMove, R"({"from":"a","to":"b","reply":true,"ok":true,"mode":"Bogus"})",
                         &message),
           Status::InvalidArgument);
}

TEST(protocol_codec_kotlin_wire_replay) {
  // 为什么单独一条：R-05 的证伪实验要证明「Kotlin 造出来的字节真的送进 native 解码器」。
  // Android 单测把 FileMsg/FileBrowseMsg/FileOpsMsg 构造的报文写到
  // apps/android/app/build/wire-kotlin/（同一台机器先跑单测、再跑 ctest）。
  // CI 的 android-unit 与 native-* 是独立 job，native 车道没有这份产物——这里如实跳过；
  // 上面那条 wire 夹具用例在两条车道都跑，不依赖 Kotlin 的构建产物。
  const std::filesystem::path dir =
      std::filesystem::path(NYCDESK_REPO_ROOT) / "apps/android/app/build/wire-kotlin";
  const std::vector<std::filesystem::path> files = ListFixtureFiles(dir);
  if (files.empty()) {
    std::fprintf(stdout, "  (跳过：%s 不存在；先跑 Android 单测再跑这条)\n", dir.string().c_str());
    return;
  }
  for (const auto& file : files) {
    WireFixture fixture;
    const std::filesystem::path metadata =
        std::filesystem::path(NYCDESK_FIXTURE_DIR) / "kotlin" / file.filename();
    if (!LoadWireFixture(metadata, &fixture)) {
      std::fprintf(stdout, "  (Kotlin 报文 %s 没有同名夹具)\n", file.filename().string().c_str());
    }
    CHECK(LoadWireFixture(metadata, &fixture));
    if (!LoadWireFixture(metadata, &fixture)) {
      continue;
    }
    const std::string wire = ReadPath(file);
    CHECK(!wire.empty());
    if (wire.empty()) {
      continue;
    }
    Message message;
    const Status status = DecodeMessage(static_cast<MsgID>(fixture.msg_id), wire, &message);
    if (!nycdesk::IsOk(status)) {
      std::fprintf(stdout, "  (Kotlin 报文 %s 解码失败 status=%s，JSON=%s)\n",
                   file.filename().string().c_str(), nycdesk::StatusName(status), wire.c_str());
    }
    CHECK(nycdesk::IsOk(status));
  }
}

// ---- 被控端 register 候选地址：默认不能把 127.0.0.1 登记出去 ----
// 真机事故链：被控端默认监听 127.0.0.1，register 原样上报 → 手机 candidate
// 拿到 127.0.0.1 → 连回自身。下面三条把「决策 + wire 编码」整条都钉住。
TEST(protocol_codec_candidate_address_defaults_to_lan) {
  const std::vector<std::string> probed{"127.0.0.1", "169.254.12.34", "192.168.110.228"};
  const nycdesk::host::CandidateAddressPlan plan =
      nycdesk::host::PlanCandidateAddress("127.0.0.1", "", probed);

  CheckText(plan.candidate_addr, "192.168.110.228", "默认候选地址");
  CheckText(plan.listen_addr, "0.0.0.0", "默认监听地址");
  CHECK(!nycdesk::host::IsLoopbackAddress(plan.candidate_addr));

  // 把决策结果真的写进 register 再走一遍 wire：手机拿到的就是 LAN IP。
  nycdesk::protocol::SignalingRegister reg{};
  nycdesk::protocol::Candidate candidate{};
  candidate.addr = plan.candidate_addr;
  candidate.port = 47777;
  candidate.proto = "tcp";
  candidate.kind = "host";
  candidate.priority = 100;
  reg.candidates.push_back(candidate);
  reg.device_id = "dev-lan";
  reg.pub_key = {0x10, 0x20, 0x30};
  reg.capabilities = {"input", "video"};
  reg.profile = "office";

  const std::string wire = EncodeMessage(Message{reg});
  Message decoded;
  CHECK(nycdesk::IsOk(DecodeMessage(MsgID::SignalingRegister, wire, &decoded)));
  const auto* parsed = std::get_if<nycdesk::protocol::SignalingRegister>(&decoded);
  CHECK(parsed != nullptr);
  if (parsed != nullptr) {
    CHECK_EQ(parsed->candidates.size(), static_cast<std::size_t>(1));
    if (!parsed->candidates.empty()) {
      CheckText(parsed->candidates[0].addr, "192.168.110.228", "wire 中的候选地址");
      CHECK(parsed->candidates[0].addr != "127.0.0.1");
    }
  }
}

// 启动横幅给人看的地址：回环/APIPA/通配/组播不能出现在「让主控端连这个」的提示里，
// 重复探测结果只留一条。它不参与候选决策（那是 PlanCandidateAddress 的事），
// 但用户会照着这行输地址——列错一条就是把"连不上"写进了界面。
TEST(protocol_codec_lan_ipv4_banner_candidates) {
  const std::vector<std::string> probed{
      "127.0.0.1", "169.254.12.34", "0.0.0.0", "224.0.0.1",
      "192.168.110.228", "10.0.0.5", "192.168.110.228"};
  const std::vector<std::string> banner = nycdesk::host::LanIPv4Candidates(probed);
  CHECK_EQ(banner.size(), static_cast<std::size_t>(2));
  if (banner.size() == 2) {
    CheckText(banner[0], "192.168.110.228", "第一条可用地址");
    CheckText(banner[1], "10.0.0.5", "第二条可用地址");
  }
  CHECK(nycdesk::host::LanIPv4Candidates({}).empty());
  CHECK(nycdesk::host::LanIPv4Candidates({"127.0.0.1"}).empty());
}

TEST(protocol_codec_candidate_address_explicit_advertise_wins) {
  const std::vector<std::string> probed{"127.0.0.1", "192.168.110.228"};

  // 显式 --advertise 127.0.0.1 保留为回环自测入口，监听也不被改写。
  const nycdesk::host::CandidateAddressPlan loopback =
      nycdesk::host::PlanCandidateAddress("127.0.0.1", "127.0.0.1", probed);
  CheckText(loopback.candidate_addr, "127.0.0.1", "显式回环候选");
  CheckText(loopback.listen_addr, "127.0.0.1", "显式回环监听");

  // 通配监听 + 能探测到 LAN IP：不再强制要求 --advertise。
  const nycdesk::host::CandidateAddressPlan wildcard =
      nycdesk::host::PlanCandidateAddress("0.0.0.0", "", probed);
  CheckText(wildcard.candidate_addr, "192.168.110.228", "通配监听时的候选");
  CheckText(wildcard.listen_addr, "0.0.0.0", "通配监听保持");
  CHECK(!wildcard.needs_explicit_advertise);

  // 通配监听且确实没有 LAN IP：仍然要求显式指定，避免把 0.0.0.0 登记出去。
  const nycdesk::host::CandidateAddressPlan none =
      nycdesk::host::PlanCandidateAddress("0.0.0.0", "", {});
  CHECK(none.needs_explicit_advertise);
}

// --advertise host:port：给端口就是**登记端口的覆盖值**（走中继/隧道时用）。
// 事故：`--advertise 100.27.204.28:8443` 被整串当成 host，登记出去是
// {addr:"100.27.204.28:8443", port:47777}，主控端拿它建 InetSocketAddress 直接抛
// UnknownHostException——包都没发出去，看起来却像"服务器没回"。
TEST(protocol_codec_candidate_address_advertise_splits_host_and_port) {
  const std::vector<std::string> probed{"192.168.110.228"};
  const nycdesk::host::CandidateAddressPlan plan =
      nycdesk::host::PlanCandidateAddress("127.0.0.1", "100.27.204.28:8443", probed);
  CheckText(plan.candidate_addr, "100.27.204.28", "advertise 里的 host");
}

TEST(protocol_codec_candidate_address_advertise_plain_ip_unchanged) {
  const std::vector<std::string> probed{"192.168.110.228"};
  const nycdesk::host::CandidateAddressPlan plan =
      nycdesk::host::PlanCandidateAddress("127.0.0.1", "192.168.1.7", probed);
  CheckText(plan.candidate_addr, "192.168.1.7", "纯 IP 保持原样");
  CHECK_EQ(plan.candidate_port, static_cast<std::uint16_t>(0));  // 0 = 沿用监听端口
  CHECK(plan.error.empty());
}

TEST(protocol_codec_candidate_address_advertise_port_is_a_separate_field) {
  const std::vector<std::string> probed{"192.168.110.228"};
  const nycdesk::host::CandidateAddressPlan plan =
      nycdesk::host::PlanCandidateAddress("127.0.0.1", "100.27.204.28:8443", probed);
  CheckText(plan.candidate_addr, "100.27.204.28", "host 与端口必须分开");
  // 端口单独成字段，调用方才有机会"登记 8443 但监听 47777"。
  CHECK_EQ(plan.candidate_port, static_cast<std::uint16_t>(8443));
  CHECK(plan.error.empty());
  // 监听地址不受 advertise 的端口影响。
  CheckText(plan.listen_addr, "0.0.0.0", "监听仍在本地端口");

  // 真正发到信令上的那条候选：addr 是纯 host、port 是覆盖值。
  // 这是手机拿到的东西，比"决策对象对不对"更接近现场。
  nycdesk::protocol::SignalingRegister reg{};
  nycdesk::protocol::Candidate candidate{};
  candidate.addr = plan.candidate_addr;
  candidate.port = plan.candidate_port != 0 ? plan.candidate_port : 47777;
  candidate.proto = "tcp";
  candidate.kind = "host";
  candidate.priority = 100;
  reg.candidates.push_back(candidate);
  reg.device_id = "dev-tunnel";
  reg.pub_key = {0x10, 0x20, 0x30};
  reg.capabilities = {"input", "video"};
  reg.profile = "office";

  Message decoded;
  CHECK(nycdesk::IsOk(DecodeMessage(MsgID::SignalingRegister, EncodeMessage(Message{reg}), &decoded)));
  const auto* parsed = std::get_if<nycdesk::protocol::SignalingRegister>(&decoded);
  CHECK(parsed != nullptr);
  if (parsed != nullptr && !parsed->candidates.empty()) {
    CheckText(parsed->candidates[0].addr, "100.27.204.28", "wire 中的候选 host");
    CHECK_EQ(parsed->candidates[0].port, static_cast<std::uint16_t>(8443));
  }
}

TEST(protocol_codec_candidate_address_advertise_rejects_bad_port) {
  const std::vector<std::string> probed{"192.168.110.228"};
  // 打错的 --advertise 必须**报出来**：静默忽略会让被控端登记一个连不上的候选，
  // 现场只表现为「手机连不上」，没人会想到是启动参数被吃了。
  for (const char* bad : {"100.27.204.28:0", "100.27.204.28:70000", "100.27.204.28:abc",
                          "100.27.204.28:", ":8443", "100.27.204.28:+8443"}) {
    const nycdesk::host::CandidateAddressPlan plan =
        nycdesk::host::PlanCandidateAddress("127.0.0.1", bad, probed);
    CHECK(!plan.error.empty());
    CHECK(plan.candidate_addr.empty());
    CHECK_EQ(plan.candidate_port, static_cast<std::uint16_t>(0));
  }
  // 多个冒号 = IPv6 字面量：暂不支持，按现状原样透传（端口沿用监听端口），不报错。
  const nycdesk::host::CandidateAddressPlan v6 =
      nycdesk::host::PlanCandidateAddress("127.0.0.1", "fe80::1", probed);
  CHECK(v6.error.empty());
  CheckText(v6.candidate_addr, "fe80::1", "IPv6 字面量原样透传");
  CHECK_EQ(v6.candidate_port, static_cast<std::uint16_t>(0));
}

TEST(protocol_codec_candidate_address_advertise_loopback_with_port) {
  const std::vector<std::string> probed{"192.168.110.228"};
  const nycdesk::host::CandidateAddressPlan plan =
      nycdesk::host::PlanCandidateAddress("127.0.0.1", "127.0.0.1:9", probed);
  // 拆出来的是纯 IP，所以仍然被认成回环：监听地址不该被改成 0.0.0.0。
  CHECK(nycdesk::host::IsLoopbackAddress(plan.candidate_addr));
  CheckText(plan.listen_addr, "127.0.0.1", "回环自测不改监听");
  CHECK_EQ(plan.candidate_port, static_cast<std::uint16_t>(9));
}

TEST(protocol_codec_candidate_address_select_lan_ipv4) {
  const std::vector<std::string> probed{"10.0.0.5", "172.16.1.9", "192.168.110.228", "127.0.0.1"};
  CheckText(nycdesk::host::SelectLanIPv4(probed), "192.168.110.228", "私网网段优先级");
  CHECK(nycdesk::host::SelectLanIPv4({"127.0.0.1"}).empty());
  CHECK(nycdesk::host::SelectLanIPv4({"0.0.0.0", "169.254.1.1", "224.0.0.1"}).empty());
  CHECK(nycdesk::host::SelectLanIPv4({"1.2.3.999", "8.8.8.8"}) == std::string("8.8.8.8"));
}

// ---------------------------------------------------------------------------
// session.keyframe_request（id=7）：往返 + 与 bye 的判别边界
// ---------------------------------------------------------------------------
// 为什么要单独守判别边界：这条消息与 session.bye **都以 "reason" 为键**。
// 判别写成「有 reason 就是 bye」会把关键帧请求吞成会话结束（现象：一请求关键帧，
// 会话立刻报 peer_bye，画面永远停在最后一帧）；写成「有 reason 就是 keyframe_request」
// 则会把真正的 Bye 当成请求（现象：对端退出后本地还在傻等帧）。
// 所以两个方向都要断言，而且 bye 的 reason 是自由文本（"peer finished"），
// keyframe_request 的 reason 是枚举 wire 名（Gap/Nack/...）——判据就建立在这个差别上。
TEST(protocol_codec_keyframe_request_roundtrip) {
  using namespace nycdesk::protocol;

  KeyframeRequest request;
  request.reason = KeyframeReason::Gap;
  request.frame_id = 42;
  request.stream_id = 2;
  CheckRoundTrip(MsgID::KeyframeRequest, request, "KeyframeRequest(Gap)");

  // 生成物的编码器必须把 reason 写成枚举 wire 名，而不是数字：
  // 数字会让「reason 是枚举名」这个判别前提直接失效。
  const std::string encoded = EncodeMessage(Message{request});
  CHECK(encoded.find("\"Gap\"") != std::string::npos);

  // 反例：缺必填 reason、reason 不是合法枚举名，都必须拒收（不许静默取 0）。
  KeyframeRequest decoded;
  CHECK(!DecodeKeyframeRequest("{\"frame_id\":1}", &decoded));
  CHECK(!DecodeKeyframeRequest("{\"reason\":\"Unknown\",\"frame_id\":1}", &decoded));
}

TEST(protocol_codec_keyframe_request_dispatch_not_confused_with_bye) {
  using namespace nycdesk::protocol;
  const auto looks_like_keyframe_request = [](const std::string& text) {
    nycdesk::json::Value root;
    if (!nycdesk::IsOk(nycdesk::json::Parse(text, &root))) {
      return false;
    }
    return IsKeyframeRequestJson(root);
  };

  KeyframeRequest request;
  request.reason = KeyframeReason::Recovery;
  request.frame_id = 7;
  const std::string request_json = EncodeKeyframeRequest(request);
  CHECK(looks_like_keyframe_request(request_json));

  Bye coded;
  coded.code = "done";
  coded.reason = "peer finished";
  CHECK(!looks_like_keyframe_request(EncodeBye(coded)));
  // 只有 reason、没有 code 的自由文本 Bye 也必须留在 Bye 分支里。
  Bye reason_only;
  reason_only.reason = "peer finished";
  CHECK(!looks_like_keyframe_request(EncodeBye(reason_only)));
  // 反过来：有 code 的 bye 即使 reason 恰好等于枚举名，也不能被抢走。
  Bye tricky;
  tricky.code = "done";
  tricky.reason = "Gap";
  CHECK(!looks_like_keyframe_request(EncodeBye(tricky)));
  // Input 的判据最宽（带 kind），不能被 keyframe_request 抢走。
  Input input;
  input.kind = InputKind::Key;
  input.seq = 1;
  CHECK(!looks_like_keyframe_request(EncodeInput(input)));
}

TEST(protocol_codec_error_code_role_conflict_capability_roundtrip) {
  using namespace nycdesk::protocol;

  // 只验本轮新增里实际有产出点的两条（另两条见 peer_session.hpp 的 TODO）：
  // 错误码 → session.error 的 wire JSON → 解回码名 → 再 ParseErrorCode 回到枚举。
  const ErrorCode codes[] = {ErrorCode::RoleConflict, ErrorCode::CapabilityUnsupported};
  const std::uint8_t expected_ids[] = {14, 16};
  for (std::size_t index = 0; index < 2; ++index) {
    const ErrorCode code = codes[index];
    CHECK_EQ(static_cast<int>(code), static_cast<int>(expected_ids[index]));

    Error message;
    message.code = std::string(ErrorCodeName(code));
    message.message = "capability probe";
    CheckRoundTrip(MsgID::Error, message, "Error(code)");

    const std::string encoded = EncodeMessage(Message{message});
    Error decoded;
    CHECK(DecodeError(encoded, &decoded));
    CHECK(decoded.code == std::string(ErrorCodeName(code)));

    ErrorCode parsed{};
    CHECK(ParseErrorCode(decoded.code, &parsed));
    CHECK(parsed == code);
    CHECK(!ParseErrorCode("NOT_A_CODE", &parsed));
  }
}

// schema_rev 32：锁屏画面共享的状态推送（session.lock_share_state，id=58）。
//
// 这条消息存在的唯一理由：共享起不来时主控端**只能看到黑屏**。所以测试钉住三件事：
//   1. 四种失败原因 + 三条状态都能原样往返（少一个取值，用户就少一条能照做的提示）；
//   2. 判别键是 action=LockShareState（不靠 state 取值不相交），且不能被 lock_state 抢走；
//   3. 它在回声通道里必须被认成会话控制消息 —— 认不出会让 count 模式把整条会话判成
//      「回声无法解码」（与 schema_rev 13 的 lock_state 是同一个坑）。
TEST(protocol_codec_lock_share_state_roundtrip) {
  using namespace nycdesk::protocol;
  LockShareState sharing{};
  sharing.action = ControlAction::LockShareState;
  sharing.seq = 1;
  sharing.state = LockSharePhase::Sharing;
  sharing.reason = LockShareReason::Ok;
  CheckRoundTrip(MsgID::LockShareState, sharing, "lock_share_state");

  const std::string sharing_wire = EncodeLockShareState(sharing);
  // 判别键必须在线上：没有 action 时它只能靠 state 取值与 camera_state 区分。
  CHECK(sharing_wire.find("\"action\":\"LockShareState\"") != std::string::npos);
  CHECK(sharing_wire.find("\"state\":\"Sharing\"") != std::string::npos);
  CHECK(sharing_wire.find("\"reason\":\"Ok\"") != std::string::npos);
  // 正常状态不写 message（空串省略）：线上不该出现一个空的解释字段。
  CHECK(sharing_wire.find("\"message\"") == std::string::npos);

  // 四种失败原因逐一往返：它们是主控端四个不同动作的唯一依据。
  const LockShareReason reasons[] = {LockShareReason::ServiceUnavailable,
                                     LockShareReason::ServiceBusy,
                                     LockShareReason::ServiceTooOld, LockShareReason::Local};
  for (const LockShareReason reason : reasons) {
    LockShareState failed{};
    failed.action = ControlAction::LockShareState;
    failed.seq = 2;
    failed.state = LockSharePhase::Failed;
    failed.reason = reason;
    failed.message = "失败原因原文";
    CheckRoundTrip(MsgID::LockShareState, failed, "lock_share_state");
    LockShareState decoded{};
    CHECK(DecodeLockShareState(EncodeLockShareState(failed), &decoded));
    CHECK(decoded.state == LockSharePhase::Failed);
    CHECK(decoded.reason == reason);
    CHECK_EQ(decoded.message, std::string("失败原因原文"));
  }

  // 判别：只认 action=LockShareState + state。lock_state 不能被它抢走，反之亦然。
  nycdesk::json::Value node;
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(sharing_wire, &node)));
  CHECK(IsLockShareStateJson(node));
  CHECK(!IsLockStateJson(node));
  LockState lock_state{};
  lock_state.action = ControlAction::LockState;
  lock_state.seq = 3;
  lock_state.state = SessionLockState::Locked;
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(EncodeLockState(lock_state), &node)));
  CHECK(!IsLockShareStateJson(node));
  // 缺 state / 缺 action 都不是这条消息。
  CHECK(nycdesk::IsOk(
      nycdesk::json::Parse(R"({"action":"LockShareState","seq":1})", &node)));
  CHECK(!IsLockShareStateJson(node));
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(R"({"seq":1,"state":"Sharing"})", &node)));
  CHECK(!IsLockShareStateJson(node));

  // 必填与非法取值：缺 reason / 未知 reason / 未知 state 一律拒绝。
  // 放过未知 reason 的后果是主控端把一条它不认识的失败画成「共享已建立」。
  LockShareState missing_reason{};
  CHECK(!DecodeLockShareState(R"({"action":"LockShareState","seq":1,"state":"Failed"})",
                              &missing_reason));
  LockShareState bad_reason{};
  CHECK(!DecodeLockShareState(
      R"({"action":"LockShareState","seq":1,"state":"Failed","reason":"Whatever"})",
      &bad_reason));
  LockShareState bad_state{};
  CHECK(!DecodeLockShareState(
      R"({"action":"LockShareState","seq":1,"state":"Sleeping","reason":"Ok"})", &bad_state));

  // 回声通道：它必须落在「会话控制族」里（否则 count 模式判整条会话失败）。
  CHECK(LooksLikeSessionControl(sharing_wire));
  LockShareState failed_sample{};
  failed_sample.action = ControlAction::LockShareState;
  failed_sample.seq = 4;
  failed_sample.state = LockSharePhase::Failed;
  failed_sample.reason = LockShareReason::ServiceBusy;
  CHECK(LooksLikeSessionControl(EncodeLockShareState(failed_sample)));
}

// schema_rev 12：会话控制族（lock_screen / privacy_screen + 两条 ack）的编解码与形状判别。
//
// 这里同时钉住两件容易一起坏掉的事：
//   1. 字段口径（seq 必填、action 必填、bool 不省略）—— 线上少一个键，对端就认不出消息；
//   2. 判别函数（请求 vs ack）—— 判错了的后果不是「一条消息读不出」，而是把请求当 ack
//      回一条 ack、或把 ack 当未知消息回错，两端互刷错误。
TEST(protocol_codec_session_control_roundtrip) {
  using namespace nycdesk::protocol;

  LockScreen lock;
  lock.action = ControlAction::LockScreen;
  lock.seq = 42;
  CheckRoundTrip(MsgID::LockScreen, lock, "LockScreen");

  LockScreenAck lock_ack;
  lock_ack.action = ControlAction::LockScreen;
  lock_ack.seq = 42;
  lock_ack.ok = false;
  lock_ack.lock_error = 5;  // ERROR_ACCESS_DENIED：会话不可交互时的典型值
  lock_ack.error_code = "INTERNAL";
  lock_ack.message = "LockWorkStation failed on this host";
  CheckRoundTrip(MsgID::LockScreenAck, lock_ack, "LockScreenAck");

  PrivacyScreen privacy;
  privacy.action = ControlAction::PrivacyScreen;
  privacy.seq = 7;
  privacy.enabled = true;
  CheckRoundTrip(MsgID::PrivacyScreen, privacy, "PrivacyScreen");

  PrivacyScreenAck privacy_ack;
  privacy_ack.action = ControlAction::PrivacyScreen;
  privacy_ack.seq = 7;
  privacy_ack.ok = true;
  privacy_ack.enabled = true;
  privacy_ack.capture_excluded = false;  // 降级：远端也会黑
  CheckRoundTrip(MsgID::PrivacyScreenAck, privacy_ack, "PrivacyScreenAck");

  // 成功路径的可选字符串缺省：error_code / message 都不落键（与其它消息同一条判据）。
  LockScreenAck ok_ack;
  ok_ack.action = ControlAction::LockScreen;
  ok_ack.seq = 1;
  ok_ack.ok = true;
  const std::string ok_wire = EncodeLockScreenAck(ok_ack);
  CHECK(ok_wire.find("error_code") == std::string::npos);
  CHECK(ok_wire.find("message") == std::string::npos);
  // bool / 整数必须**无条件**落键：ack 的判别靠 ok 是否出现（见 protocol_dispatch.hpp），
  // 省略一个 false 就会让一条 ack 变成「请求」。
  CHECK(ok_wire.find("\"ok\":true") != std::string::npos);
  CHECK(ok_wire.find("\"lock_error\":0") != std::string::npos);

  // 锁状态推送（schema_rev 13）：单向、无 ok。两个方向各跑一遍 ——
  // Locked 与 Unlocked 都必须能原样往返，否则客户端要么永远显示「已锁屏」，
  // 要么永远显示「可控制」，而这两种错法在界面上都只表现为「按钮不对」。
  LockState unlocked_state;
  {
    LockState locked_state;
    locked_state.action = ControlAction::LockState;
    locked_state.seq = 3;
    locked_state.state = SessionLockState::Locked;
    CheckRoundTrip(MsgID::LockState, locked_state, "LockState");

    unlocked_state.action = ControlAction::LockState;
    unlocked_state.seq = 4;
    unlocked_state.state = SessionLockState::Unlocked;
    const std::string unlocked_wire = EncodeLockState(unlocked_state);
    CHECK(unlocked_wire.find("\"state\":\"Unlocked\"") != std::string::npos);
    // 推送没有请求/应答之分：线上不许出现 ok，否则会被 ack 判据抢走。
    CHECK(unlocked_wire.find("\"ok\"") == std::string::npos);
    // 回声通道里它必须被判出来并跳过（2026-11-28：不判就会把整条会话判成
    // 「回声无法解码」，ffi_smoke 因此间歇红）。
    CHECK(LooksLikeLockState(unlocked_wire));
    CHECK(!LooksLikeLockState(R"({"action":"LockScreen","seq":1})"));
    CHECK(!LooksLikeLockState(R"({"action":"LockState","seq":1})"));  // 缺 state：不是推送
    CHECK(!LooksLikeLockState("{}"));
    CHECK(!LooksLikeLockState("not json at all"));
    LockState decoded{};
    CHECK(DecodeLockState(unlocked_wire, &decoded));
    CHECK(decoded.state == SessionLockState::Unlocked);
    CHECK_EQ(decoded.seq, 4U);
  }

  // ---- 判别：action 决定是哪一族，ok 决定是请求还是 ack ----
  nycdesk::json::Value node;
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(EncodeLockScreen(lock), &node)));
  CHECK(IsLockScreenJson(node));
  CHECK(!IsLockScreenAckJson(node));
  CHECK(!IsPrivacyScreenJson(node));

  CHECK(nycdesk::IsOk(nycdesk::json::Parse(EncodeLockScreenAck(lock_ack), &node)));
  CHECK(IsLockScreenAckJson(node));
  CHECK(!IsLockScreenJson(node));
  CHECK(!IsPrivacyScreenAckJson(node));

  CHECK(nycdesk::IsOk(nycdesk::json::Parse(EncodePrivacyScreen(privacy), &node)));
  CHECK(IsPrivacyScreenJson(node));
  CHECK(!IsPrivacyScreenAckJson(node));
  CHECK(!IsLockScreenJson(node));

  CHECK(nycdesk::IsOk(nycdesk::json::Parse(EncodePrivacyScreenAck(privacy_ack), &node)));
  CHECK(IsPrivacyScreenAckJson(node));
  CHECK(!IsPrivacyScreenJson(node));
  CHECK(!IsLockScreenAckJson(node));

  CHECK(nycdesk::IsOk(nycdesk::json::Parse(EncodeLockState(unlocked_state), &node)));
  CHECK(IsLockStateJson(node));
  // 反向必须全假：锁状态推送一旦被读成 lock_screen，宿主会把一条状态当成「请锁屏」，
  // 用户点开界面就被锁一次。
  CHECK(!IsLockScreenJson(node));
  CHECK(!IsLockScreenAckJson(node));
  CHECK(!IsPrivacyScreenJson(node));
  CHECK(!IsPrivacyScreenAckJson(node));

  // ---- 整族判别（回声通道用它跳过控制消息，见 protocol_dispatch.hpp）----
  // 正例：三种控制消息与两种 ack 都必须被认出来。回声会话收到其中任何一条都不该失败。
  CHECK(LooksLikeSessionControl(EncodeLockScreen(lock)));
  CHECK(LooksLikeSessionControl(EncodeLockScreenAck(lock_ack)));
  CHECK(LooksLikeSessionControl(EncodePrivacyScreen(privacy)));
  CHECK(LooksLikeSessionControl(EncodePrivacyScreenAck(privacy_ack)));
  CHECK(LooksLikeSessionControl(EncodeLockState(unlocked_state)));
  // 反例：Input 回声、诊断统计、bye、空对象、非 JSON 一律不算控制消息 ——
  // 否则回声通道会把真正的输入当成"控制消息"吞掉，会话看起来通过、一条输入都没落地。
  nycdesk::protocol::Input echo_input;
  echo_input.kind = nycdesk::protocol::InputKind::Key;
  echo_input.seq = 9;
  echo_input.scan_code = 0x1E;
  echo_input.down = true;
  CHECK(!LooksLikeSessionControl(EncodeInput(echo_input)));
  InputStats dispatch_stats{};
  dispatch_stats.applied = 1;
  CHECK(!LooksLikeSessionControl(EncodeInputStats(dispatch_stats)));
  CHECK(!LooksLikeSessionControl(R"({"code":"done","reason":"peer finished"})"));
  CHECK(!LooksLikeSessionControl("{}"));
  CHECK(!LooksLikeSessionControl("not json at all"));

  // 空对象既不是请求也不是 ack：会话层的兜底分支靠这条判据保证「{} 不会被当成锁屏」。
  CHECK(nycdesk::IsOk(nycdesk::json::Parse("{}", &node)));
  CHECK(!IsLockScreenJson(node));
  CHECK(!IsLockScreenAckJson(node));
  CHECK(!IsPrivacyScreenJson(node));
  CHECK(!IsPrivacyScreenAckJson(node));
  CHECK(!IsLockStateJson(node));

  // ---- 必填与非法取值 ----
  {
    LockScreen missing_seq{};
    // 少了 seq：必填键缺失必须拒绝。放过它的后果是 ack 回显一个 0，
    // 客户端把「第 0 号请求的应答」对上一条早就不存在的请求。
    CHECK(!DecodeLockScreen(R"({"action":"LockScreen"})", &missing_seq));
    LockScreen missing_action{};
    CHECK(!DecodeLockScreen(R"({"seq":1})", &missing_action));
    LockScreen bad_action{};
    CHECK(!DecodeLockScreen(R"({"action":"Reboot","seq":1})", &bad_action));
    PrivacyScreen missing_enabled{};
    CHECK(!DecodePrivacyScreen(R"({"action":"PrivacyScreen","seq":1})", &missing_enabled));
    // 锁状态推送：缺 state / 未知 state 一律拒绝。放过未知取值的后果是把「本端不认识的状态」
    // 当成解锁，客户端会在真正锁着的机器上显示「控制可用」。
    LockState missing_state{};
    CHECK(!DecodeLockState(R"({"action":"LockState","seq":1})", &missing_state));
    LockState bad_state{};
    CHECK(!DecodeLockState(R"({"action":"LockState","seq":1,"state":"Sleeping"})", &bad_state));
  }
}

// schema_rev 38：privacy_screen 的 block_input / monitors 与 ack 的 input_blocked。
// 老对端（不带新键）必须按默认值解码；新端编码必须写出 bool 字段（判别/兼容口径）。
TEST(protocol_codec_privacy_screen_rev38_fields) {
  using namespace nycdesk::protocol;
  PrivacyScreen request;
  request.action = ControlAction::PrivacyScreen;
  request.seq = 9;
  request.enabled = true;
  request.block_input = true;
  request.monitors = {1, 3};
  const std::string wire = EncodePrivacyScreen(request);
  CHECK(wire.find("\"block_input\":true") != std::string::npos);
  CHECK(wire.find("\"monitors\":[1,3]") != std::string::npos);
  PrivacyScreen decoded{};
  CHECK(DecodePrivacyScreen(wire, &decoded));
  CHECK(decoded.block_input);
  CHECK_EQ(decoded.monitors.size(), std::size_t{2});
  CHECK_EQ(decoded.monitors[0], 1U);
  CHECK_EQ(decoded.monitors[1], 3U);

  // 老主控端（rev ≤ 37）的线上形态：没有 block_input / monitors 键 → 默认 false / 空。
  PrivacyScreen legacy{};
  CHECK(DecodePrivacyScreen(R"({"action":"PrivacyScreen","seq":1,"enabled":true})", &legacy));
  CHECK(!legacy.block_input);
  CHECK(legacy.monitors.empty());

  // 新端编码缺省值：block_input=false 仍落键（bool 不省略），monitors 空表落 []。
  PrivacyScreen defaults;
  defaults.action = ControlAction::PrivacyScreen;
  defaults.seq = 2;
  defaults.enabled = false;
  const std::string default_wire = EncodePrivacyScreen(defaults);
  CHECK(default_wire.find("\"block_input\":false") != std::string::npos);
  CHECK(default_wire.find("\"monitors\":[]") != std::string::npos);

  // ack 的 input_blocked：往返 + 老形态缺键按 false。
  PrivacyScreenAck ack;
  ack.action = ControlAction::PrivacyScreen;
  ack.seq = 9;
  ack.ok = true;
  ack.enabled = true;
  ack.capture_excluded = true;
  ack.input_blocked = true;
  const std::string ack_wire = EncodePrivacyScreenAck(ack);
  CHECK(ack_wire.find("\"input_blocked\":true") != std::string::npos);
  PrivacyScreenAck ack_decoded{};
  CHECK(DecodePrivacyScreenAck(ack_wire, &ack_decoded));
  CHECK(ack_decoded.input_blocked);
  PrivacyScreenAck legacy_ack{};
  CHECK(DecodePrivacyScreenAck(
      R"({"action":"PrivacyScreen","seq":1,"ok":true,"enabled":true,"capture_excluded":true})",
      &legacy_ack));
  CHECK(!legacy_ack.input_blocked);

  // 未知键忽略（向前兼容）：带未来字段的 JSON 仍能解码。
  PrivacyScreen future{};
  CHECK(DecodePrivacyScreen(
      R"({"action":"PrivacyScreen","seq":1,"enabled":true,"future_field":123})", &future));
  CHECK(future.enabled);
}
