// PeerSession 反证优先单测：版本拒绝 / 租约门控 / BYE 与断链释放 / 双方向媒体分流。
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "fake_socket.hpp"
#include "mini_test.hpp"
#include "nycdesk/errors_gen.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "nycdesk/transport/send_queue.hpp"

namespace {

using namespace nycdesk;

using protocol::Hello;
using protocol::Input;
using protocol::MediaHeader;
using session::kCameraStreamId;
using session::kDesktopStreamId;
using session::kDirectionClientToHost;
using session::kAudioStreamId;
using session::kDirectionHostAudio;
using session::kDirectionHostToClient;
using session::PeerSession;
using session::PeerSessionConfig;
using session::ReleaseCause;
using session::SessionPhase;
using test::FakeSocket;
using test::FakeSocketPair;
using transport::Channel;
using transport::ChannelConfig;
using transport::ChannelState;
using transport::MakeConnectedChannel;
using transport::Socket;

struct ConnectedPair {
  FakeSocketPair sockets;
  std::unique_ptr<Channel> a;
  std::unique_ptr<Channel> b;
  FakeSocket* a_raw{nullptr};
  FakeSocket* b_raw{nullptr};
};

ConnectedPair MakePair(FakeClock& clock) {
  ConnectedPair pair;
  pair.a_raw = pair.sockets.TakeA();
  pair.b_raw = pair.sockets.TakeB();
  const ChannelConfig config;
  pair.a = MakeConnectedChannel(std::unique_ptr<Socket>(pair.a_raw), config, clock);
  pair.b = MakeConnectedChannel(std::unique_ptr<Socket>(pair.b_raw), config, clock);
  return pair;
}

ByteSpan SpanOf(const std::vector<std::uint8_t>& bytes) {
  return MakeSpan(bytes.data(), bytes.size());
}

ByteSpan SpanOf(const std::string& text) {
  return MakeSpan(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}

std::vector<std::uint8_t> MakeFrame(std::uint32_t frame_id, std::uint8_t stream_id,
                                    std::uint8_t fill) {
  MediaHeader header;
  header.version = protocol::kProtocolVersion;
  header.kind = static_cast<std::uint8_t>(protocol::MediaKind::Video);
  header.flags = static_cast<std::uint16_t>(1u << static_cast<unsigned>(protocol::MediaFlags::EndOfFrame));
  header.frame_id = frame_id;
  header.frag_index = 0;
  header.frag_total = 1;
  header.timestamp_ms = frame_id * 10u;
  header.stream_id = stream_id;

  const auto packed = protocol::PackMediaHeader(header);
  std::vector<std::uint8_t> packet(packed.begin(), packed.end());
  for (int index = 0; index < 8; ++index) {
    packet.push_back(fill);
  }
  return packet;
}

Input MakeKeyInput(std::uint32_t seq) {
  Input input;
  input.kind = protocol::InputKind::Key;
  input.seq = seq;
  input.scan_code = 0x1E;
  input.down = true;
  return input;
}

std::size_t CountCause(const PeerSession& session, ReleaseCause cause) {
  std::size_t count = 0;
  for (const auto& event : session.releases()) {
    if (event.cause == cause) {
      ++count;
    }
  }
  return count;
}

std::vector<std::uint8_t> TakeBytes(PeerSession& session, const std::string& direction,
                                    MediaHeader* header) {
  std::vector<std::uint8_t> bytes;
  if (!session.TakeFrame(direction, &bytes, header)) {
    return {};
  }
  return bytes;
}

}  // namespace

// 远程解锁的口令在**三份内存**里都必须被抹掉：request.password、json 解析树、wire 缓冲。
// wire 缓冲是这里能直接观察的一份：报文处理完之后，原来那段字节里不该再出现口令。
// 画面开关（schema_rev 36，NYCD-433 任务 B）：线上一条 video_enable 要能被对端
// 收到并交给处理器 —— 「关画面不停键鼠」的入口在这条 wire 上，wire 不通什么都谈不上。
TEST(peer_session_video_enable_roundtrip_reaches_handler) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  int seen = 0;
  bool seen_enabled = true;
  std::string seen_detail;
  session.SetVideoEnableHandler([&](const protocol::VideoEnable& request) {
    ++seen;
    seen_enabled = request.enabled;
    seen_detail = request.detail;
  });

  protocol::VideoEnable request{};
  request.enabled = false;
  request.detail = "session lane off";
  const std::string body = protocol::EncodeVideoEnable(request);
  std::vector<std::uint8_t> packet(body.begin(), body.end());
  session.HandlePacket(packet, 0);
  CHECK_EQ(seen, 1);
  CHECK(!seen_enabled);
  CHECK_EQ(seen_detail, "session lane off");
}

// 没有 handler 的端（主控端）收到 video_enable 必须静默忽略：不能当成未知消息回
// 错误、更不能关会话 —— 双向消息里「对面不认识」不等于「对面报错」。
TEST(peer_session_video_enable_without_handler_is_ignored) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  protocol::VideoEnable request{};
  request.enabled = false;
  const std::string body = protocol::EncodeVideoEnable(request);
  std::vector<std::uint8_t> packet(body.begin(), body.end());
  session.HandlePacket(packet, 0);
  // 只断言「会话活着」抓不住走错分支的情形：如果这条被当成未知消息回了
  // VERSION_UNSUPPORTED，phase 照样是 Active。所以把「没被当未知消息」也钉住。
  CHECK_EQ(session.phase(), SessionPhase::Active);
  CHECK_EQ(session.unsupported_messages(), std::uint64_t{0});
}

TEST(peer_session_unlock_wipes_password_from_wire_bytes) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  int seen = 0;
  session.SetUnlockHandler([&seen](const protocol::Unlock& request, protocol::UnlockAck* ack) {
    ++seen;
    CHECK(request.password == "hunter2-NYCD248");
    ack->ok = false;
    ack->error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::UnlockWrongPassword));
  });

  protocol::Unlock unlock;
  unlock.action = protocol::ControlAction::Unlock;
  unlock.seq = 1;
  const std::string password = "hunter2-NYCD248";
  unlock.password = password;
  const std::string body = protocol::EncodeUnlock(unlock);
  std::vector<std::uint8_t> packet(body.begin(), body.end());
  session.HandlePacket(packet, 0);
  CHECK_EQ(seen, 1);

  const auto found = std::search(packet.begin(), packet.end(), password.begin(), password.end());
  CHECK(found == packet.end());
}

// 解锁 handler 不许占着会话循环。
//
// 2026-12-21 窗口 4 的 W3-host.log 实测：同步 handler 把循环占了 9.6 秒
// （`host_slow_tick dur_us=9611063` / `host_slow_loop pump_us=9611063`），期间不 Tick 也不读
// 对端心跳，`peer_idle_ms` 涨到 9185 —— 传输层按 heartbeat×miss=9s 判死对端，通道关闭，
// 循环下一拍走 `release_all("通道关闭")` → `serve_session_end`，用户被踢回主页。
// 失败要等满 9s、成功秒回，所以只有失败路径会断；失败重试是解锁场景的常态路径。
//
// 这条用例钉住两件事：①分派立刻返回（循环能继续 Tick/读心跳）；②ack 由下一拍 Pump 发出。
TEST(peer_session_async_unlock_does_not_block_the_loop) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  std::atomic<int> completed{0};
  session.SetAsyncUnlockHandler([&completed](const protocol::Unlock& request,
                                             PeerSession::UnlockCompletion done) {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    protocol::UnlockAck ack{};
    ack.action = protocol::ControlAction::Unlock;
    ack.seq = request.seq;
    ack.ok = false;
    ack.error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::UnlockWrongPassword));
    ++completed;
    done(ack);
  });

  protocol::Unlock unlock;
  unlock.action = protocol::ControlAction::Unlock;
  unlock.seq = 7;
  unlock.password = "hunter2-NYCD326";
  const std::string body = protocol::EncodeUnlock(unlock);
  std::vector<std::uint8_t> packet(body.begin(), body.end());

  const auto started = std::chrono::steady_clock::now();
  session.HandlePacket(packet, 0);
  const auto elapsed = std::chrono::steady_clock::now() - started;
  // 分派必须立刻返回：handler 睡 300ms，这里给 100ms 的余量（真机上这条差 9.6 秒）。
  CHECK(elapsed < std::chrono::milliseconds(100));

  // 这一刻 ack 还没发出去（worker 还在睡）。
  std::vector<std::uint8_t> incoming;
  CHECK_EQ(pair.a->PollMessage(&incoming), Status::NotFound);

  // 等 worker 完成，再让会话循环把 ack 发出去。
  std::vector<std::uint8_t> ack_bytes;
  for (int i = 0; i < 200 && ack_bytes.empty(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    (void)session.Pump();
    if (pair.a->PollMessage(&incoming) == Status::Ok) {
      ack_bytes = incoming;
    }
  }
  CHECK_EQ(completed.load(), 1);
  CHECK(!ack_bytes.empty());
  protocol::UnlockAck ack{};
  const std::string ack_text(ack_bytes.begin(), ack_bytes.end());
  CHECK(protocol::DecodeUnlockAck(ack_text, &ack));
  CHECK_EQ(ack.seq, static_cast<std::uint32_t>(7));
  CHECK(!ack.ok);
  CHECK_EQ(ack.error_code, std::string("UNLOCK_WRONG_PASSWORD"));
}

TEST(peer_session_rejects_old_version) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  Hello hello;
  hello.version = 1;  // 本端为 2
  hello.platform = protocol::Platform::Windows;

  CHECK_EQ(session.Negotiate(hello), Status::NotSupported);
  CHECK_EQ(session.phase(), SessionPhase::Closed);
  CHECK_EQ(session.last_error_code(), std::string("VERSION_UNSUPPORTED"));
  CHECK_EQ(pair.b->state(), ChannelState::Closed);
}

TEST(peer_session_bye_releases_both_directions) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  protocol::Bye bye;
  bye.code = "done";
  bye.reason = "peer finished";
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeBye(bye))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK(session.peer_bye());
  CHECK_EQ(session.phase(), SessionPhase::Closed);
  CHECK_EQ(CountCause(session, ReleaseCause::Bye), static_cast<std::size_t>(2));
  CHECK_EQ(session.releases().size(), static_cast<std::size_t>(2));
}

// NYCD-87：**非致命** session.error 不许结束会话。
//
// 事故形态：主控端发 session.config 超出被控端能力，被控端按协议回一条
// CAPABILITY_UNSUPPORTED（fatal=false）；旧实现末尾那条 bye 判据是「有 code 或
// reason」，于是这条错误被读成「对端要结束会话」，整条会话被杀。
//
// 这条用例守两件事：① 错误按消息类型分流（不落进 bye）；② 会话真的还能用 ——
// 所以错误之后还要在同一条通道上收一条输入，而不是只看 phase 字段。
TEST(peer_session_non_fatal_error_keeps_session_usable) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  int errors_reported = 0;
  protocol::Error seen{};
  session.SetErrorHandler([&errors_reported, &seen](const protocol::Error& error) {
    ++errors_reported;
    seen = error;
  });
  int input_handled = 0;
  session.SetInputHandler([&input_handled](const Input&, const std::string&) {
    ++input_handled;
    return Status::Ok;
  });

  protocol::Error error;
  error.code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported));
  error.message = "requested CONFIG exceeds this endpoint's encoder capabilities";
  error.fatal = false;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeError(error))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(session.errors_received(), std::uint64_t{1});
  CHECK_EQ(errors_reported, 1);
  CHECK_EQ(seen.code, std::string("CAPABILITY_UNSUPPORTED"));
  CHECK_EQ(session.last_error_code(), std::string("CAPABILITY_UNSUPPORTED"));
  // 会话没被关：不是 bye、没有释放、phase 仍是 Active，也没被记成「丢弃的消息」。
  CHECK(!session.peer_bye());
  CHECK_EQ(session.phase(), SessionPhase::Active);
  CHECK_EQ(session.releases().size(), static_cast<std::size_t>(0));
  CHECK_EQ(session.dropped_messages(), std::uint64_t{0});

  // 「还能用」的判据：同一条通道上紧接着的一条输入仍然到达处理器。
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeInput(MakeKeyInput(11)))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);
  CHECK_EQ(input_handled, 1);
  CHECK_EQ(session.input_applied(), std::uint64_t{1});
  CHECK_EQ(session.phase(), SessionPhase::Active);

  // 未知错误码（老对端/新对端）按可继续处理：严重性不许猜。
  protocol::Error unknown;
  unknown.code = "SOME_FUTURE_CODE";
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeError(unknown))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);
  CHECK_EQ(session.errors_received(), std::uint64_t{2});
  CHECK_EQ(session.phase(), SessionPhase::Active);
}

// 致命错误仍然结束会话：fatal=true 是对端在协议里明确的「这条会话不能再继续」。
TEST(peer_session_fatal_error_closes_session) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  int errors_reported = 0;
  session.SetErrorHandler([&errors_reported](const protocol::Error&) { ++errors_reported; });

  protocol::Error error;
  error.code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::Internal));
  error.message = "invariant broken";
  error.fatal = true;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeError(error))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(session.errors_received(), std::uint64_t{1});
  CHECK_EQ(errors_reported, 1);  // 致命错误也要上报，上层才知道具体码
  CHECK(session.peer_bye());
  CHECK_EQ(session.phase(), SessionPhase::Closed);
  // 两个方向都释放，且原因记成 PeerError 而不是 Bye：日志要能区分「对端正常收工」。
  CHECK_EQ(CountCause(session, ReleaseCause::PeerError), static_cast<std::size_t>(2));
  CHECK_EQ(CountCause(session, ReleaseCause::Bye), static_cast<std::size_t>(0));
}

// 身份/认证类错误即使 fatal 字段缺失也必须结束会话（白名单，不依赖对端自述）。
TEST(peer_session_identity_error_without_fatal_flag_closes_session) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  protocol::Error error;
  error.code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::IdentityChanged));
  error.fatal = false;  // 老对端/降级实现可能不带这个字段
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeError(error))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(session.last_error_code(), std::string("IDENTITY_CHANGED"));
  CHECK(session.peer_bye());
  CHECK_EQ(session.phase(), SessionPhase::Closed);
  CHECK_EQ(CountCause(session, ReleaseCause::PeerError), static_cast<std::size_t>(2));
}

// 兼容口径：只有 code 的报文在 JSON 上与「只有 code 的 bye」无法区分，仍按 bye 处理。
// 这条用例把那个决定钉住 —— 否则下一次有人「顺手收窄」bye 判据时，老对端的 bye 会被
// 当成未知消息，回一条 VERSION_UNSUPPORTED 后两端互刷错误。
TEST(peer_session_bare_code_message_is_still_bye) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  int errors_reported = 0;
  session.SetErrorHandler([&errors_reported](const protocol::Error&) { ++errors_reported; });

  CHECK_EQ(pair.a->SendMessage(SpanOf(std::string("{\"code\":\"done\"}"))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK(session.peer_bye());
  CHECK_EQ(session.phase(), SessionPhase::Closed);
  CHECK_EQ(session.errors_received(), std::uint64_t{0});
  CHECK_EQ(errors_reported, 0);
  CHECK_EQ(CountCause(session, ReleaseCause::Bye), static_cast<std::size_t>(2));
  CHECK_EQ(session.dropped_messages(), std::uint64_t{0});
}

// bye 是**正面**判据：带自由文本 reason 的未知消息不许把会话关掉（审查 3.1）。
//
// 老判据是「有 code 或 reason，且不是 error / keyframe_request」，于是 bye 成了所有未被
// 前面分支认领的消息的归宿。已设计好的 session.cursor_fallback{baked, reason} 正是下一个
// 形状：新端给老端发光标降级 → 老端直接 Closed + FireBoth(Bye) → "升级一端就断线"。
//
// 两条都要红过：
//   ① 未知消息（带 reason）—— 改回负面判据时，这条必然红（会话被关）；
//   ② 真 bye —— 把判据写成恒 false 时，这条必然红（会话不关）。
TEST(peer_session_bye_is_positive_key_set_criterion) {
  // 谓词层：三种"带自由文本 reason 的非 bye 消息"都不许是 bye（各自都有别的专有键）。
  {
    const char* const others[] = {
        R"({"seq":3,"out_width":1280,"reason":"Geometry"})",          // viewport_ack
        R"({"action":1,"running":true,"reason":"UserRequested"})",    // unlock_service_state
        R"({"baked":true,"reason":"no_shapes"})",                     // cursor_fallback
        R"({"fatal":false,"code":"CAPABILITY_UNSUPPORTED","message":"x"})",  // error
        R"({"reason":"Gap","frame_id":7,"stream_id":0})",             // keyframe_request
    };
    for (const char* text : others) {
      json::Value root;
      CHECK_EQ(json::Parse(text, &root), Status::Ok);
      CHECK(!protocol::IsByeJson(root));
    }
    // 正面那一侧：只有 code / reason 的才是 bye（含老对端的"只有 code"）。
    const char* const byes[] = {R"({"code":"done"})", R"({"reason":"user quit"})",
                                R"({"code":"done","reason":"user quit"})"};
    for (const char* text : byes) {
      json::Value root;
      CHECK_EQ(json::Parse(text, &root), Status::Ok);
      CHECK(protocol::IsByeJson(root));
    }
    // 例外那一条单独钉住：`{"reason":"Gap"}` 只有 reason、但 reason 是枚举名，它同时是
    // 合法的 keyframe_request（frame_id/stream_id 在 schema 里可选）—— 按 bye 读会把一条
    // 丢包恢复请求变成"对端退出"，所以 keyframe 在这里赢，而且这是形状判据、不靠分派顺序。
    {
      json::Value root;
      CHECK_EQ(json::Parse(R"({"reason":"Gap"})", &root), Status::Ok);
      CHECK(!protocol::IsByeJson(root));
      CHECK(protocol::IsKeyframeRequestJson(root));
    }
    // 空对象从来不是 bye（与今天一致）。
    json::Value empty = json::Value::MakeObject();
    CHECK(!protocol::IsByeJson(empty));
  }

  // 会话层：把①真的走一遍。老判据下这一条会让 phase 变 Closed、两个方向都 Fire(Bye)。
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  CHECK_EQ(pair.a->SendMessage(SpanOf(std::string(R"({"baked":true,"reason":"no_shapes"})"))),
           Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK(!session.peer_bye());                                     // ① 不许关
  CHECK_EQ(session.phase(), SessionPhase::Active);
  CHECK_EQ(session.releases().size(), static_cast<std::size_t>(0));
  // 「没关」不能靠"什么都没处理"实现：这条消息必须被认出来是**未知**并计数。
  CHECK_EQ(session.dropped_messages(), std::uint64_t{1});
  CHECK_EQ(session.unsupported_messages(), std::uint64_t{1});

  // ② 真 bye 仍然必须关：静默收下未知消息之后，会话还必须是活的、能被 Bye 结束。
  CHECK_EQ(pair.a->SendMessage(SpanOf(std::string(R"({"code":"normal","reason":"用户退出"})"))),
           Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);
  CHECK(session.peer_bye());
  CHECK_EQ(session.phase(), SessionPhase::Closed);
  CHECK_EQ(CountCause(session, ReleaseCause::Bye), static_cast<std::size_t>(2));
}

// 未知消息的回错要限速（审查 6.2）：老端被 60 Hz 的新端消息打成错误风暴。
//
// 两条都要红过：
//   ① 同一瞬间灌 120 条 → 回包数必须远小于 120（改动前是 120 条）；
//   ② 单独一条未知消息 → 仍然要有一条 VERSION_UNSUPPORTED（防止限速把第一条也吞掉）。
TEST(peer_session_unknown_message_reply_is_rate_limited) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  config.unsupported_reply_interval_ms = 1000;
  PeerSession session(*pair.b, clock, config);

  const std::string unknown = R"({"baked":true,"reason":"no_shapes"})";
  const auto send_unknown = [&pair, &session, &unknown]() {
    CHECK_EQ(pair.a->SendMessage(SpanOf(unknown)), Status::Ok);
    pair.a->Tick(0);
    CHECK_EQ(session.Pump(), Status::Ok);
  };

  // ② 第一条必须回：没有任何反馈的话，排障只能靠猜。
  send_unknown();
  CHECK_EQ(session.errors_sent(), std::uint64_t{1});
  CHECK_EQ(session.unsupported_messages(), std::uint64_t{1});
  CHECK_EQ(session.unsupported_replies_suppressed(), std::uint64_t{0});

  // ① 同一瞬间再灌 119 条（= 一秒内 120 条，时钟不动）：一条都不再回。
  for (int index = 0; index < 119; ++index) {
    send_unknown();
  }
  CHECK_EQ(session.unsupported_messages(), std::uint64_t{120});
  CHECK_EQ(session.errors_sent(), std::uint64_t{1});
  // 不静默丢：被压下去的条数要查得出来（120 条里 1 条回了，119 条被限住）。
  CHECK_EQ(session.unsupported_replies_suppressed(), std::uint64_t{119});
  CHECK_EQ(session.dropped_messages(), std::uint64_t{120});

  // 窗口过去之后，允许再回一条 —— 限速不是"只回第一条然后就永久闭嘴"。
  clock.AdvanceUs(1100ull * 1000ull);
  send_unknown();
  CHECK_EQ(session.errors_sent(), std::uint64_t{2});
  CHECK_EQ(session.unsupported_messages(), std::uint64_t{121});
  CHECK_EQ(session.unsupported_replies_suppressed(), std::uint64_t{119});

  // 会话没被这些错误带偏：仍然 Active，且没有发生任何释放。
  CHECK_EQ(session.phase(), SessionPhase::Active);
  CHECK_EQ(session.releases().size(), static_cast<std::size_t>(0));
}

// session.input_stats（id=13）：会话层必须认这条消息。
//
// 这条用例守的是两个缺陷，任何一个复发它都会红：
//   ① 分流判据：统计消息的字段全可选，若拿「解码成功」当判据，`{}`/bye/input 都会
//      被当成「全零统计」，输入回显整条消失——所以先断言同一条通道里的 Input 仍然
//      走 InputHandler、不被统计分支抢走。
//   ② 兜底分支：认不出来的 JSON 会被计成 dropped_messages_。统计消息是正常业务
//      消息，丢进 dropped 等于把「通道在正常工作」记成「丢了一条」。
TEST(peer_session_input_stats_not_counted_as_dropped) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  int input_handled = 0;
  session.SetInputHandler([&input_handled](const Input&, const std::string&) {
    ++input_handled;
    return Status::Ok;
  });
  int stats_calls = 0;
  protocol::InputStats seen{};
  session.SetInputStatsHandler([&stats_calls, &seen](const protocol::InputStats& stats) {
    ++stats_calls;
    seen = stats;
  });

  protocol::InputStats stats;
  stats.applied = 11;
  stats.dropped_stale = 2;
  stats.rejected = 3;
  stats.delivery_errors = 4;
  stats.text_applied = 5;
  stats.text_rejected = 6;
  stats.release_all_count = 7;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeInputStats(stats))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(stats_calls, 1);
  CHECK_EQ(seen.applied, std::uint64_t{11});
  CHECK_EQ(seen.dropped_stale, std::uint64_t{2});
  CHECK_EQ(seen.rejected, std::uint64_t{3});
  CHECK_EQ(seen.delivery_errors, std::uint64_t{4});
  CHECK_EQ(seen.text_applied, std::uint64_t{5});
  CHECK_EQ(seen.text_rejected, std::uint64_t{6});
  CHECK_EQ(seen.release_all_count, std::uint64_t{7});
  CHECK_EQ(session.dropped_messages(), std::uint64_t{0});
  CHECK_EQ(input_handled, 0);

  // 同一条通道上紧接着来一条正常输入：必须仍然进 InputHandler，而不是被统计分支
  // 吞成「全零统计」（这就是①要防的那个吞并）。
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeInput(MakeKeyInput(9)))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);
  CHECK_EQ(input_handled, 1);
  CHECK_EQ(stats_calls, 1);
  CHECK_EQ(session.dropped_messages(), std::uint64_t{0});

  // 空对象与 bye 都不许被当成统计（它们没有统计专有键）。
  CHECK_EQ(pair.a->SendMessage(SpanOf(std::string("{}"))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);
  CHECK_EQ(stats_calls, 1);
  CHECK_EQ(session.dropped_messages(), std::uint64_t{1});  // {} 本来就该算 dropped
}

// schema_rev 7（M6）：对端 START 里的 cursor_baked 必须真的交到主控端手上。
// 这条位在主控端是「锁定态藏不藏本地光标」的唯一依据，被静默吞掉就等于回到
// 「用户锁定后一个光标都看不见」的旧行为。
TEST(peer_session_start_handler_reports_cursor_baked) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.local_role = protocol::Role::Client;  // 主控端收被控端的 START
  PeerSession session(*pair.b, clock, config);

  int calls = 0;
  protocol::Start seen{};
  session.SetStartHandler([&calls, &seen](const protocol::Start& start) {
    ++calls;
    seen = start;
  });

  protocol::Start start;
  start.session_id = "srp-1";
  start.role = protocol::Role::Host;
  start.profile = protocol::ProfileId::Office;
  start.cursor_baked = true;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeStart(start))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);
  CHECK_EQ(calls, 1);
  CHECK(seen.cursor_baked);
  CHECK_EQ(session.dropped_messages(), std::uint64_t{0});

  // 老对端/降级后端不发这个位：必须落到 false（失败安全 → 主控端不隐藏本地光标）。
  start.cursor_baked = false;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeStart(start))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);
  CHECK_EQ(calls, 2);
  CHECK(!seen.cursor_baked);
  CHECK_EQ(session.dropped_messages(), std::uint64_t{0});
}

// schema_rev 7（Q2）：input_ack 必须进 ack 通道，而不是被输入分支吞掉。
// 判据是专有键 host_recv_us：只看 seq 会把握手回显（session.input 也带 seq）当成 ack。
TEST(peer_session_input_ack_dispatched_not_swallowed_by_input) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Client;
  PeerSession session(*pair.b, clock, config);

  int ack_calls = 0;
  protocol::InputAck seen{};
  session.SetInputAckHandler([&ack_calls, &seen](const protocol::InputAck& ack) {
    ++ack_calls;
    seen = ack;
  });
  int input_handled = 0;
  session.SetInputHandler([&input_handled](const Input&, const std::string&) {
    ++input_handled;
    return Status::Ok;
  });

  protocol::InputAck ack;
  ack.seq = 42;
  ack.host_recv_us = 123456789;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeInputAck(ack))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);
  CHECK_EQ(ack_calls, 1);
  CHECK_EQ(seen.seq, std::uint32_t{42});
  CHECK_EQ(seen.host_recv_us, std::uint64_t{123456789});
  CHECK_EQ(input_handled, 0);
  CHECK_EQ(session.dropped_messages(), std::uint64_t{0});

  // 回显的 session.input（也带 seq）不许被当成 ack。
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeInput(MakeKeyInput(7)))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);
  CHECK_EQ(ack_calls, 1);
  CHECK_EQ(input_handled, 1);
  CHECK_EQ(session.dropped_messages(), std::uint64_t{0});
}

TEST(peer_session_send_input_active_ok) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  CHECK_EQ(session.SendInput(MakeKeyInput(3)), Status::Ok);
}

TEST(peer_session_channel_closed_releases_both) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  pair.b->Close();
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(CountCause(session, ReleaseCause::ChannelClosed), static_cast<std::size_t>(2));
  CHECK_EQ(session.releases().size(), static_cast<std::size_t>(2));
}

TEST(peer_media_two_directions_interleaved) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  const auto frame_1a = MakeFrame(1, 1, 0xA1);
  const auto frame_2a = MakeFrame(2, 2, 0xB1);
  const auto frame_1b = MakeFrame(3, 1, 0xA2);
  const auto frame_2b = MakeFrame(4, 2, 0xB2);
  const auto frame_1c = MakeFrame(5, 1, 0xA3);
  const auto frame_2c = MakeFrame(6, 2, 0xB3);

  CHECK_EQ(pair.a->SendMessage(SpanOf(frame_1a)), Status::Ok);
  CHECK_EQ(pair.a->SendMessage(SpanOf(frame_2a)), Status::Ok);
  CHECK_EQ(pair.a->SendMessage(SpanOf(frame_1b)), Status::Ok);
  CHECK_EQ(pair.a->SendMessage(SpanOf(frame_2b)), Status::Ok);
  CHECK_EQ(pair.a->SendMessage(SpanOf(frame_1c)), Status::Ok);
  CHECK_EQ(pair.a->SendMessage(SpanOf(frame_2c)), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  MediaHeader header;
  const auto host_1 = TakeBytes(session, kDirectionHostToClient, &header);
  CHECK_EQ(host_1.size(), static_cast<std::size_t>(8));
  CHECK(!host_1.empty() && host_1[0] == 0xA1);
  CHECK_EQ(header.stream_id, static_cast<std::uint8_t>(1));
  const auto host_2 = TakeBytes(session, kDirectionHostToClient, &header);
  CHECK(!host_2.empty() && host_2[0] == 0xA2);
  const auto host_3 = TakeBytes(session, kDirectionHostToClient, &header);
  CHECK(!host_3.empty() && host_3[0] == 0xA3);

  const auto client_1 = TakeBytes(session, kDirectionClientToHost, &header);
  CHECK(!client_1.empty() && client_1[0] == 0xB1);
  CHECK_EQ(header.stream_id, static_cast<std::uint8_t>(2));
  const auto client_2 = TakeBytes(session, kDirectionClientToHost, &header);
  CHECK(!client_2.empty() && client_2[0] == 0xB2);
  const auto client_3 = TakeBytes(session, kDirectionClientToHost, &header);
  CHECK(!client_3.empty() && client_3[0] == 0xB3);
}

// 一条音频包：kind=Audio、stream_id=3、带 duration_ms（抖动缓冲靠它算水位）。
std::vector<std::uint8_t> MakeAudioFrame(std::uint32_t frame_id, std::uint8_t duration_ms) {
  MediaHeader header;
  header.version = protocol::kProtocolVersion;
  header.kind = static_cast<std::uint8_t>(protocol::MediaKind::Audio);
  header.flags =
      static_cast<std::uint16_t>(1u << static_cast<unsigned>(protocol::MediaFlags::EndOfFrame));
  header.frame_id = frame_id;
  header.frag_index = 0;
  header.frag_total = 1;
  header.timestamp_ms = frame_id * 21u;
  header.stream_id = kAudioStreamId;
  header.duration_ms = duration_ms;
  const auto packed = protocol::PackMediaHeader(header);
  std::vector<std::uint8_t> packet(packed.begin(), packed.end());
  for (int index = 0; index < 8; ++index) {
    packet.push_back(0xC7);
  }
  return packet;
}

// 第三路流（被控端麦克风 → 主控端，stream_id=3）必须从**自己的方向**取得到。
//
// 这条守的是「界面说正在播放、一帧也没到」：帧被存进 kDirectionHostAudio，而收包方只排空
// host_to_client —— 两边看起来都正常（状态机在跑、播放设备开着），只有声音没有。
// 反向也要断言：视频方向**不许**混进音频帧（混进去会让"序号跳空=丢包"的判定对两路都失真）。
TEST(peer_media_audio_stream_lands_in_its_own_direction) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  CHECK_EQ(pair.a->SendMessage(SpanOf(MakeAudioFrame(1, 21))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  MediaHeader header;
  CHECK(TakeBytes(session, kDirectionHostToClient, &header).empty());
  const auto bytes = TakeBytes(session, kDirectionHostAudio, &header);
  CHECK(!bytes.empty());
  CHECK(!bytes.empty() && bytes[0] == 0xC7);
  CHECK_EQ(header.stream_id, static_cast<std::uint8_t>(kAudioStreamId));
  CHECK_EQ(header.duration_ms, static_cast<std::uint8_t>(21));
}

TEST(peer_media_stream_demux_stats) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  for (std::uint32_t index = 1; index <= 3; ++index) {
    CHECK_EQ(pair.a->SendMessage(SpanOf(MakeFrame(index, 1, 0x11))), Status::Ok);
    CHECK_EQ(pair.a->SendMessage(SpanOf(MakeFrame(index, 2, 0x22))), Status::Ok);
  }
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  MediaHeader header;
  for (int index = 0; index < 3; ++index) {
    CHECK(!TakeBytes(session, kDirectionHostToClient, &header).empty());
    CHECK(!TakeBytes(session, kDirectionClientToHost, &header).empty());
  }

  const std::optional<media::VideoRecvStats> host_stats = session.MediaStats(kDirectionHostToClient);
  const std::optional<media::VideoRecvStats> client_stats =
      session.MediaStats(kDirectionClientToHost);
  CHECK(host_stats.has_value());
  CHECK(client_stats.has_value());
  CHECK_EQ(host_stats->frames, static_cast<std::uint64_t>(3));
  CHECK_EQ(client_stats->frames, static_cast<std::uint64_t>(3));
  CHECK_EQ(host_stats->dropped, static_cast<std::uint64_t>(0));
  CHECK_EQ(client_stats->dropped, static_cast<std::uint64_t>(0));
}

// 生产读哪本账，这里就断言哪本账（2026-12-13 B2 / NYCD-252 F01）。
//
// `video_rx lost=` 与码率反馈里的 lost_frames 读的都是 MediaStats(dir, kDesktopStreamId)，
// 不是全量。旧实现里 lost 只写进全量、生产读单路 → 丢帧恒 0，而单元测试读的也是全量，
// 于是测试自己把 bug 盖住了。这条用例走的是**生产的取数口**：桌面流跳号必须能被读到。
TEST(peer_media_lost_lands_in_desktop_stream_ledger) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  // 桌面流：1 号之后直接 3 号 —— 2 号没到，丢 1 帧。
  CHECK_EQ(pair.a->SendMessage(SpanOf(MakeFrame(1, kDesktopStreamId, 0x11))), Status::Ok);
  CHECK_EQ(pair.a->SendMessage(SpanOf(MakeFrame(3, kDesktopStreamId, 0x33))), Status::Ok);
  // 摄像头流同时有连续帧：两路各自的序号，不共用基线。
  CHECK_EQ(pair.a->SendMessage(SpanOf(MakeFrame(1, kCameraStreamId, 0x21))), Status::Ok);
  CHECK_EQ(pair.a->SendMessage(SpanOf(MakeFrame(2, kCameraStreamId, 0x22))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  const std::optional<media::VideoRecvStats> desktop =
      session.MediaStats(kDirectionHostToClient, kDesktopStreamId);
  CHECK(desktop.has_value());
  CHECK_EQ(desktop->lost, static_cast<std::uint64_t>(1));
  // 全量是各路之和：同一件事在两处读到的必须相等，否则就是又长了第二本账。
  const std::optional<media::VideoRecvStats> total = session.MediaStats(kDirectionHostToClient);
  CHECK(total.has_value());
  CHECK_EQ(total->lost, static_cast<std::uint64_t>(1));
  const std::optional<media::VideoRecvStats> camera =
      session.MediaStats(kDirectionHostToClient, kCameraStreamId);
  CHECK(camera.has_value());
  CHECK_EQ(camera->lost, static_cast<std::uint64_t>(0));
}

TEST(peer_media_silent_direction_releases_after_activity) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  config.silent_release_ms = 3000;
  PeerSession session(*pair.b, clock, config);

  CHECK_EQ(pair.a->SendMessage(SpanOf(MakeFrame(1, 1, 0x33))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  clock.AdvanceUs(3100 * 1000);
  pair.a->Tick(3100);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(CountCause(session, ReleaseCause::SilentTimeout), static_cast<std::size_t>(1));
  CHECK_EQ(session.releases().size(), static_cast<std::size_t>(1));
  CHECK_EQ(session.releases()[0].direction, std::string(kDirectionHostToClient));
}


// ---------------------------------------------------------------------------
// keyframe_request（id=7）闭环 + 两条错误码的产出点
// ---------------------------------------------------------------------------
// 背景：FrameAssembler::PollKeyframeRequest() 在合入本组用例之前**全仓零调用者**——
// 组帧器一直在正确地请求关键帧，但没有任何一层把它变成线上的 session.keyframe_request，
// 于是「丢包后花屏不恢复」在真机上表现为偶发且不可诊断。这组用例守的就是那段接线。

namespace {

// 一片一片地喂一帧：只有「未收齐的帧」才会让组帧器算出跨帧跳跃，
// 单分片帧跑完全程都碰不到 gap 判定（那正是旧行为看起来「没问题」的原因）。
std::vector<std::uint8_t> MakeFragment(std::uint32_t frame_id, std::uint16_t index,
                                       std::uint16_t total) {
  MediaHeader header;
  header.version = protocol::kProtocolVersion;
  header.kind = static_cast<std::uint8_t>(protocol::MediaKind::Video);
  header.stream_id = 1;  // host_to_client
  header.frame_id = frame_id;
  header.frag_index = index;
  header.frag_total = total;
  const auto packed = protocol::PackMediaHeader(header);
  std::vector<std::uint8_t> packet(packed.begin(), packed.end());
  for (int byte = 0; byte < 4; ++byte) {
    packet.push_back(0x11);
  }
  return packet;
}

// 从「对端」读一条 JSON：先让本端 Tick 一次把发送缓冲写出去（SendMessage 只入队）。
bool ReadPeerJson(Channel& peer, PeerSession& session, std::string* out) {
  (void)session.Pump();
  std::vector<std::uint8_t> bytes;
  if (peer.PollMessage(&bytes) != Status::Ok) {
    return false;
  }
  out->assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  return true;
}

protocol::Config MakeConfig(protocol::Codec codec, protocol::Chroma chroma,
                            std::uint16_t max_width, std::uint16_t max_height) {
  protocol::Config message;
  message.profile = protocol::ProfileId::Office;
  message.codec = codec;
  message.chroma = chroma;
  message.max_width = max_width;
  message.max_height = max_height;
  return message;
}

}  // namespace

TEST(peer_session_frame_gap_sends_keyframe_request) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  // 先正常收一帧（2 片收齐），再留一帧**半截**，然后跳到 frame 10：
  // 跳跃 8 > frame_gap_drop(2)，组帧器必须请求关键帧。
  std::vector<std::uint8_t> first = MakeFragment(1, 0, 2);
  std::vector<std::uint8_t> second = MakeFragment(1, 1, 2);
  std::vector<std::uint8_t> half = MakeFragment(2, 0, 2);
  std::vector<std::uint8_t> jumped = MakeFragment(10, 0, 2);
  CHECK_EQ(pair.a->SendMessage(SpanOf(first)), Status::Ok);
  CHECK_EQ(pair.a->SendMessage(SpanOf(second)), Status::Ok);
  CHECK_EQ(pair.a->SendMessage(SpanOf(half)), Status::Ok);
  CHECK_EQ(pair.a->SendMessage(SpanOf(jumped)), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(session.keyframe_requests_sent(), static_cast<std::uint64_t>(1));

  // 线上必须真有一条 keyframe_request，而且 reason 是 Gap、frame_id 是触发它的那一帧。
  std::string wire;
  CHECK(ReadPeerJson(*pair.a, session, &wire));
  protocol::KeyframeRequest request{};
  CHECK(protocol::DecodeKeyframeRequest(wire, &request));
  CHECK(request.reason == protocol::KeyframeReason::Gap);
  CHECK_EQ(request.frame_id, static_cast<std::uint32_t>(10));
  // 只请求一次：同一帧的后续分片不该反复触发（否则每丢一帧就刷一串请求）。
  CHECK_EQ(session.keyframe_requests_sent(), static_cast<std::uint64_t>(1));
}

TEST(peer_session_keyframe_request_dispatched_to_handler) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  int calls = 0;
  protocol::KeyframeRequest seen{};
  session.SetKeyframeRequestHandler([&](const protocol::KeyframeRequest& request) {
    ++calls;
    seen = request;
    return Status::Ok;
  });

  protocol::KeyframeRequest request{};
  request.reason = protocol::KeyframeReason::UserRequest;
  request.frame_id = 33;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeKeyframeRequest(request))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(calls, 1);
  CHECK(seen.reason == protocol::KeyframeReason::UserRequest);
  CHECK_EQ(seen.frame_id, static_cast<std::uint32_t>(33));
  CHECK_EQ(session.keyframe_requests_received(), static_cast<std::uint64_t>(1));
  // 认不出来会落进兜底分支被计成 dropped——那等于把「通道正常工作」记成「丢了一条」。
  CHECK_EQ(session.dropped_messages(), static_cast<std::uint64_t>(0));
  // 请求关键帧不是结束会话：phase/peer_bye 必须原样。
  CHECK_EQ(session.phase(), SessionPhase::Active);
  CHECK(!session.peer_bye());
}

TEST(peer_session_bye_not_swallowed_by_keyframe_dispatch) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  int calls = 0;
  session.SetKeyframeRequestHandler([&calls](const protocol::KeyframeRequest&) {
    ++calls;
    return Status::Ok;
  });

  protocol::Bye bye;
  bye.reason = "peer finished";  // 只有自由文本 reason，没有 code
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeBye(bye))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(calls, 0);
  CHECK(session.peer_bye());
  CHECK_EQ(session.phase(), SessionPhase::Closed);
}

TEST(peer_session_role_conflict_on_conflicting_start) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  protocol::Start first;
  first.session_id = "s-1";
  first.role = protocol::Role::Client;
  first.roles = {"host", "client"};
  first.active_direction = kDirectionHostToClient;
  first.profile = protocol::ProfileId::Office;
  CHECK_EQ(session.Start(first), Status::Ok);
  CHECK_EQ(session.active_direction(), std::string(kDirectionHostToClient));

  // 第二条 START 把生效方向翻过来：本端已按 host_to_client 建立媒体/注入语义，
  // 静默接受会让「谁注入谁」在两个方向之间反复横跳。必须报 ROLE_CONFLICT 并拒收。
  protocol::Start conflicting = first;
  conflicting.session_id = "s-2";
  conflicting.active_direction = kDirectionClientToHost;
  CHECK_EQ(session.Start(conflicting), Status::InvalidArgument);

  CHECK_EQ(session.active_direction(), std::string(kDirectionHostToClient));
  CHECK_EQ(session.last_error_code(), std::string("ROLE_CONFLICT"));
  CHECK_EQ(session.errors_sent(), static_cast<std::uint64_t>(1));

  std::string wire;
  CHECK(ReadPeerJson(*pair.a, session, &wire));
  protocol::Error error{};
  CHECK(protocol::DecodeError(wire, &error));
  CHECK(error.code == std::string(protocol::ErrorCodeName(protocol::ErrorCode::RoleConflict)));
  CHECK(!error.fatal);  // 会话还能继续：只是这一条 START 被拒

  // 同方向重复 START 是幂等重协商，不该报错。
  protocol::Start again = first;
  again.session_id = "s-3";
  CHECK_EQ(session.Start(again), Status::Ok);
  CHECK_EQ(session.errors_sent(), static_cast<std::uint64_t>(1));
}

// S-12：空方向 START（老对端/重发）不能把已绑定的方向与 roles 抹掉，否则第三条 START
// 就能翻转控制方向。
TEST(peer_session_empty_direction_start_keeps_binding) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  protocol::Start first;
  first.session_id = "s-1";
  first.role = protocol::Role::Client;
  first.roles = {"host", "client"};
  first.active_direction = kDirectionHostToClient;
  first.profile = protocol::ProfileId::Office;
  CHECK_EQ(session.Start(first), Status::Ok);

  protocol::Start empty = first;
  empty.session_id = "s-2";
  empty.active_direction.clear();
  empty.roles = {"client", "host"};
  CHECK_EQ(session.Start(empty), Status::Ok);
  CHECK_EQ(session.active_direction(), std::string(kDirectionHostToClient));
  CHECK_EQ(session.roles().size(), static_cast<std::size_t>(2));
  if (session.roles().size() == 2) {
    CHECK_EQ(session.roles()[0], std::string("host"));
  }

  protocol::Start flip = first;
  flip.session_id = "s-3";
  flip.active_direction = kDirectionClientToHost;
  CHECK_EQ(session.Start(flip), Status::InvalidArgument);
  CHECK_EQ(session.last_error_code(), std::string("ROLE_CONFLICT"));
  CHECK_EQ(session.active_direction(), std::string(kDirectionHostToClient));
}

TEST(peer_session_capability_unsupported_on_config) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  // 能力判定由 runner 注入（平台层 QueryCaps 的真值），会话层只负责把
  // NotSupported 翻译成线上错误码——它不认识编码器，也不该认识。
  int checks = 0;
  session.SetConfigHandler([&checks](const protocol::Config& message) {
    ++checks;
    return message.codec == protocol::Codec::H264 ? Status::Ok : Status::NotSupported;
  });

  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeConfig(
               MakeConfig(protocol::Codec::H265, protocol::Chroma::Yuv420, 1920, 1080)))),
           Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(checks, 1);
  CHECK_EQ(session.last_error_code(), std::string("CAPABILITY_UNSUPPORTED"));
  CHECK_EQ(session.errors_sent(), static_cast<std::uint64_t>(1));

  std::string wire;
  CHECK(ReadPeerJson(*pair.a, session, &wire));
  protocol::Error error{};
  CHECK(protocol::DecodeError(wire, &error));
  CHECK(error.code ==
        std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported)));

  // 支持得起的 CONFIG 不产生任何错误码（不许「先报错再说」）。
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeConfig(
               MakeConfig(protocol::Codec::H264, protocol::Chroma::Yuv420, 1920, 1080)))),
           Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);
  CHECK_EQ(checks, 2);
  CHECK_EQ(session.errors_sent(), static_cast<std::uint64_t>(1));
  std::vector<std::uint8_t> unexpected;
  CHECK(pair.a->PollMessage(&unexpected) == Status::NotFound);
}

// schema_rev 12：锁屏请求必须真的落到注入点（handler），并把 ack 原样写回给对端。
//
// 这里用假 handler 而不是真后端：本用例要证明的是**分派链**（线上 JSON → 判别 →
// 解码 → handler → ack 编码 → 发回），不是 LockWorkStation 能不能成功——那件事在
// 无人值守的 CI 上根本不能测（会真的把机器锁掉）。
TEST(peer_session_lock_screen_dispatched_and_acked) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  int calls = 0;
  std::uint32_t seen_seq = 0;
  bool throw_inside = false;
  session.SetLockScreenHandler([&](const protocol::LockScreen& request,
                                   protocol::LockScreenAck* ack) {
    ++calls;
    seen_seq = request.seq;
    ack->action = protocol::ControlAction::LockScreen;
    ack->seq = request.seq;
    ack->ok = true;
    ack->lock_error = 0;
    if (throw_inside) {
      throw 1;
    }
  });

  protocol::LockScreen request{};
  request.action = protocol::ControlAction::LockScreen;
  request.seq = 42;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeLockScreen(request))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(calls, 1);
  CHECK_EQ(seen_seq, static_cast<std::uint32_t>(42));
  CHECK_EQ(session.control_requests_handled(), static_cast<std::uint64_t>(1));
  CHECK_EQ(session.dropped_messages(), static_cast<std::uint64_t>(0));

  std::string wire;
  CHECK(ReadPeerJson(*pair.a, session, &wire));
  protocol::LockScreenAck ack{};
  CHECK(protocol::DecodeLockScreenAck(wire, &ack));
  CHECK(ack.action == protocol::ControlAction::LockScreen);
  CHECK_EQ(ack.seq, static_cast<std::uint32_t>(42));
  CHECK(ack.ok);
  CHECK_EQ(ack.lock_error, 0U);

  // handler 抛异常也必须回一条「失败」而不是把会话打死：锁屏失败时对端要保持可用
  // （它还要显示失败原因、还要继续发别的消息）。
  throw_inside = true;
  request.seq = 43;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeLockScreen(request))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);
  CHECK_EQ(calls, 2);
  CHECK(!session.peer_bye());
  CHECK_EQ(session.phase(), SessionPhase::Active);
}

// 没有后端时**不许**回 ok=true：主控端会显示「已锁屏」而本机毫无反应 ——
// 那是最坏的一种错法（用户以为锁上了，转身就走）。
TEST(peer_session_lock_screen_without_handler_reports_unsupported) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  protocol::LockScreen request{};
  request.action = protocol::ControlAction::LockScreen;
  request.seq = 7;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeLockScreen(request))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  std::string wire;
  CHECK(ReadPeerJson(*pair.a, session, &wire));
  protocol::LockScreenAck ack{};
  CHECK(protocol::DecodeLockScreenAck(wire, &ack));
  CHECK(!ack.ok);
  CHECK_EQ(ack.error_code,
           std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported)));
}

// 会话锁状态推送（schema_rev 13）：宿主发得出去、客户端解得回来，而且**收到它不许当未知消息**。
//
// 为什么「吃掉」这一条值得单独立用例：这条推送本来只有被控端→主控端一个方向，宿主收到
// 说明对端在回放或者版本错位。此时落进兜底分支回一条 VERSION_UNSUPPORTED，两端就会互刷
// 错误包，日志看起来像协议坏了 —— 而这只是一个谁都没打算发的消息。
TEST(peer_session_lock_state_is_pushed_and_swallowed_inbound) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  protocol::LockState state{};
  state.action = protocol::ControlAction::LockState;
  state.seq = 5;
  state.state = protocol::SessionLockState::Locked;
  CHECK_EQ(session.SendLockState(state), Status::Ok);
  pair.b->Tick(0);

  std::string wire;
  CHECK(ReadPeerJson(*pair.a, session, &wire));
  protocol::LockState decoded{};
  CHECK(protocol::DecodeLockState(wire, &decoded));
  CHECK(decoded.state == protocol::SessionLockState::Locked);
  CHECK_EQ(decoded.seq, 5U);

  // 反方向：宿主收到一条 lock_state，只计数、不回包。
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeLockState(state))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);
  CHECK_EQ(static_cast<int>(session.control_acks_received()), 1);
  std::string unexpected;
  CHECK(!ReadPeerJson(*pair.a, session, &unexpected));
  CHECK(unexpected.empty());
}

// 隐私屏：ack 必须带**实际**状态与降级位，而不是回显请求。
TEST(peer_session_privacy_screen_ack_carries_effective_state) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  session.SetPrivacyScreenHandler([](const protocol::PrivacyScreen& request,
                                     protocol::PrivacyScreenAck* ack) {
    ack->action = protocol::ControlAction::PrivacyScreen;
    ack->seq = request.seq;
    // 模拟「要求开，但排除失败」的降级：ok=true、enabled=true、capture_excluded=false。
    ack->ok = true;
    ack->enabled = true;
    ack->capture_excluded = false;
  });

  protocol::PrivacyScreen request{};
  request.action = protocol::ControlAction::PrivacyScreen;
  request.seq = 5;
  request.enabled = true;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodePrivacyScreen(request))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  std::string wire;
  CHECK(ReadPeerJson(*pair.a, session, &wire));
  protocol::PrivacyScreenAck ack{};
  CHECK(protocol::DecodePrivacyScreenAck(wire, &ack));
  CHECK(ack.ok);
  CHECK(ack.enabled);
  CHECK(!ack.capture_excluded);
  CHECK_EQ(ack.seq, static_cast<std::uint32_t>(5));
}

// 隐私屏主控端入口（v1.32）：client.SendPrivacyScreen → host handler → ack → client handler。
// 判据用「请求 enabled=true，ack 回 enabled=true / capture_excluded=false」：证明回包走的是
// 实际状态与降级位，而不是把请求原样回显。
TEST(peer_session_privacy_screen_client_round_trip_reports_effective_state) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  PeerSessionConfig client_config;
  client_config.auto_active = true;
  client_config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, client_config);

  int handled = 0;
  host.SetPrivacyScreenHandler([&handled](const protocol::PrivacyScreen& request,
                                          protocol::PrivacyScreenAck* ack) {
    ++handled;
    ack->action = protocol::ControlAction::PrivacyScreen;
    ack->seq = request.seq;
    ack->ok = true;
    ack->enabled = true;
    ack->capture_excluded = false;  // 降级：远端也会黑
  });

  bool got = false;
  protocol::PrivacyScreenAck seen{};
  client.SetPrivacyScreenAckHandler([&got, &seen](const protocol::PrivacyScreenAck& ack) {
    got = true;
    seen = ack;
  });

  protocol::PrivacyScreen request{};
  request.action = protocol::ControlAction::PrivacyScreen;
  request.seq = 31;
  request.enabled = true;
  CHECK_EQ(client.SendPrivacyScreen(request), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  pair.b->Tick(0);
  CHECK_EQ(client.Pump(), Status::Ok);

  CHECK_EQ(handled, 1);
  CHECK(got);
  CHECK_EQ(seen.seq, static_cast<std::uint32_t>(31));
  CHECK(seen.ok);
  CHECK(seen.enabled);
  CHECK(!seen.capture_excluded);
  CHECK_EQ(client.control_acks_received(), static_cast<std::uint64_t>(1));
  CHECK_EQ(client.unsupported_messages(), static_cast<std::uint64_t>(0));
}

// 锁屏主控端入口（v1.34）：client.SendLockScreen → host handler → ack → client handler。
// 判据用「请求 seq=7，ack 回 ok=true 且带 lock_error=0」：证明回包走的是 ack 分支，
// 而不是被当成未知消息回 VERSION_UNSUPPORTED。
TEST(peer_session_lock_screen_client_round_trip_reports_ack) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  PeerSessionConfig client_config;
  client_config.auto_active = true;
  client_config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, client_config);

  int handled = 0;
  host.SetLockScreenHandler([&handled](const protocol::LockScreen& request,
                                       protocol::LockScreenAck* ack) {
    ++handled;
    ack->action = protocol::ControlAction::LockScreen;
    ack->seq = request.seq;
    ack->ok = true;
  });

  bool got = false;
  protocol::LockScreenAck seen{};
  client.SetLockScreenAckHandler([&got, &seen](const protocol::LockScreenAck& ack) {
    got = true;
    seen = ack;
  });

  protocol::LockScreen request{};
  request.action = protocol::ControlAction::LockScreen;
  request.seq = 7;
  CHECK_EQ(client.SendLockScreen(request), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  pair.b->Tick(0);
  CHECK_EQ(client.Pump(), Status::Ok);

  CHECK_EQ(handled, 1);
  CHECK(got);
  CHECK_EQ(seen.seq, static_cast<std::uint32_t>(7));
  CHECK(seen.ok);
  CHECK_EQ(seen.lock_error, std::uint32_t{0});
  CHECK_EQ(client.control_acks_received(), static_cast<std::uint64_t>(1));
  CHECK_EQ(client.unsupported_messages(), static_cast<std::uint64_t>(0));
}

// 锁状态与锁屏画面共享推送（schema_rev 13 / 32）：主控端必须收到解码后的完整消息
// （含失败原因），而不是只计数。
TEST(peer_session_lock_state_and_lock_share_state_reach_client_handlers) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  PeerSessionConfig client_config;
  client_config.auto_active = true;
  client_config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, client_config);

  bool got_lock = false;
  protocol::LockState lock_state{};
  client.SetLockStateHandler([&got_lock, &lock_state](const protocol::LockState& state) {
    got_lock = true;
    lock_state = state;
  });
  bool got_share = false;
  protocol::LockShareState share_state{};
  client.SetLockShareStateHandler(
      [&got_share, &share_state](const protocol::LockShareState& state) {
        got_share = true;
        share_state = state;
      });

  protocol::LockState locked{};
  locked.action = protocol::ControlAction::LockState;
  locked.seq = 3;
  locked.state = protocol::SessionLockState::Locked;
  CHECK_EQ(host.SendLockState(locked), Status::Ok);
  protocol::LockShareState failed{};
  failed.action = protocol::ControlAction::LockShareState;
  failed.seq = 4;
  failed.state = protocol::LockSharePhase::Failed;
  failed.reason = protocol::LockShareReason::ServiceBusy;
  failed.message = "unlock service busy";
  CHECK_EQ(host.SendLockShareState(failed), Status::Ok);
  pair.b->Tick(0);
  CHECK_EQ(client.Pump(), Status::Ok);

  CHECK(got_lock);
  CHECK_EQ(lock_state.seq, static_cast<std::uint32_t>(3));
  CHECK(lock_state.state == protocol::SessionLockState::Locked);
  CHECK(got_share);
  CHECK_EQ(share_state.seq, static_cast<std::uint32_t>(4));
  CHECK(share_state.state == protocol::LockSharePhase::Failed);
  CHECK(share_state.reason == protocol::LockShareReason::ServiceBusy);
  CHECK_EQ(share_state.message, std::string("unlock service busy"));
  CHECK_EQ(client.unsupported_messages(), static_cast<std::uint64_t>(0));
  CHECK_EQ(client.dropped_messages(), static_cast<std::uint64_t>(0));
}

// 认不出的消息必须**明确回错**（schema_rev 12）：客户端据此显示「远端版本不支持」，
// 而不是让用户以为按钮坏了 / 断线了。
TEST(peer_session_unknown_message_gets_explicit_error) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  CHECK_EQ(pair.a->SendMessage(SpanOf(std::string(R"js({"future_message":true})js"))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(session.dropped_messages(), static_cast<std::uint64_t>(1));
  CHECK_EQ(session.unsupported_messages(), static_cast<std::uint64_t>(1));

  std::string wire;
  CHECK(ReadPeerJson(*pair.a, session, &wire));
  protocol::Error error{};
  CHECK(protocol::DecodeError(wire, &error));
  CHECK(error.code ==
        std::string(protocol::ErrorCodeName(protocol::ErrorCode::VersionUnsupported)));
  CHECK(!error.fatal);
  // 回错之后会话仍然可用（这不是致命错误）。
  CHECK_EQ(session.phase(), SessionPhase::Active);
  CHECK(!session.peer_bye());
}

// 反方向：对端发回来的 ack 必须被认出来并吃掉。
// 落进兜底分支的话，两端会互刷 VERSION_UNSUPPORTED —— 一条正常 ack 被当成未知消息。
TEST(peer_session_control_ack_is_accepted_not_answered) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  protocol::LockScreenAck ack{};
  ack.action = protocol::ControlAction::LockScreen;
  ack.seq = 9;
  ack.ok = true;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeLockScreenAck(ack))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(session.control_acks_received(), static_cast<std::uint64_t>(1));
  CHECK_EQ(session.unsupported_messages(), static_cast<std::uint64_t>(0));
  CHECK_EQ(session.errors_sent(), static_cast<std::uint64_t>(0));
  CHECK_EQ(session.dropped_messages(), static_cast<std::uint64_t>(0));
}

// 控制族的失败 ack 带 error_code / message 两个自由文本键，而 bye 的判据是
// 「有 code 或 reason 键」—— 名字相近，misroute 的后果是「点一下隐私屏，会话就断了」。
TEST(peer_session_control_messages_do_not_end_session) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);
  session.SetPrivacyScreenHandler([](const protocol::PrivacyScreen& request,
                                     protocol::PrivacyScreenAck* ack) {
    ack->action = protocol::ControlAction::PrivacyScreen;
    ack->seq = request.seq;
    ack->ok = false;
    ack->enabled = false;
    ack->error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::Internal));
    ack->message = "privacy screen could not be applied";
  });

  protocol::PrivacyScreen request{};
  request.action = protocol::ControlAction::PrivacyScreen;
  request.seq = 1;
  request.enabled = true;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodePrivacyScreen(request))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK(!session.peer_bye());
  CHECK_EQ(session.phase(), SessionPhase::Active);
  CHECK_EQ(session.dropped_messages(), static_cast<std::uint64_t>(0));
}

// ---- 可视区（schema_rev 22）----
//
// 这两条用例防的是同一个事故：viewport_ack 带 `reason`，而 bye 的判据是「有 code 或
// reason 键」。判据顺序一旦挪到 bye 之后，用户放大一次就会把会话关掉 —— 而且日志里
// 只有一行正常的 bye，看起来像"对端主动退出"。
TEST(peer_session_viewport_dispatched_and_acked) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  int calls = 0;
  protocol::Viewport seen{};
  session.SetViewportHandler([&](const protocol::Viewport& viewport) {
    ++calls;
    seen = viewport;
  });

  protocol::Viewport viewport{};
  viewport.seq = 7;
  viewport.left = 16384;   // 0.25
  viewport.top = 16384;
  viewport.width = 32768;  // 0.5
  viewport.height = 32768;
  viewport.device_px_width = 960;
  viewport.device_px_height = 540;
  viewport.scale = 2.0f;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeViewport(viewport))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(calls, 1);
  CHECK_EQ(seen.seq, static_cast<std::uint32_t>(7));
  CHECK_EQ(seen.width, static_cast<std::uint16_t>(32768));
  CHECK_EQ(seen.device_px_width, static_cast<std::uint16_t>(960));
  CHECK_EQ(session.viewport_received(), static_cast<std::uint64_t>(1));
  CHECK_EQ(session.dropped_messages(), static_cast<std::uint64_t>(0));
  CHECK_EQ(session.phase(), SessionPhase::Active);
  CHECK(!session.peer_bye());

  protocol::ViewportAck ack{};
  ack.seq = 7;
  ack.source_width = 3840;
  ack.source_height = 2160;
  ack.crop_x = 960;
  ack.crop_y = 540;
  ack.crop_w = 1920;
  ack.crop_h = 1080;
  ack.out_width = 960;
  ack.out_height = 540;
  ack.reason = protocol::ViewportReason::Normal;
  CHECK_EQ(session.SendViewportAck(ack), Status::Ok);
  CHECK_EQ(session.viewport_acks_sent(), static_cast<std::uint64_t>(1));
}

TEST(peer_session_viewport_ack_with_reason_is_not_a_bye) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Client;
  PeerSession session(*pair.b, clock, config);

  int calls = 0;
  protocol::ViewportAck seen{};
  session.SetViewportAckHandler([&](const protocol::ViewportAck& ack) {
    ++calls;
    seen = ack;
  });

  protocol::ViewportAck ack{};
  ack.seq = 9;
  ack.source_width = 1920;
  ack.source_height = 1080;
  ack.crop_x = 0;
  ack.crop_y = 0;
  ack.crop_w = 1920;
  ack.crop_h = 1080;
  ack.out_width = 640;
  ack.out_height = 360;
  ack.reason = protocol::ViewportReason::Bandwidth;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeViewportAck(ack))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(calls, 1);
  CHECK(seen.reason == protocol::ViewportReason::Bandwidth);
  CHECK_EQ(seen.seq, static_cast<std::uint32_t>(9));
  CHECK_EQ(session.viewport_acks_received(), static_cast<std::uint64_t>(1));
  // 这三条是"没被 bye 吃掉"的证据：
  CHECK(!session.peer_bye());
  CHECK_EQ(session.phase(), SessionPhase::Active);
  CHECK_EQ(session.dropped_messages(), static_cast<std::uint64_t>(0));
}

// 反向：真正的 bye 仍然要能结束会话（加了 viewport 判据之后不许把 bye 一起吃了）。
TEST(peer_session_bye_still_ends_session_after_viewport) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);
  int viewports = 0;
  session.SetViewportHandler([&viewports](const protocol::Viewport&) { ++viewports; });

  protocol::Viewport viewport{};
  viewport.seq = 1;
  viewport.left = 0;
  viewport.top = 0;
  viewport.width = 65535;
  viewport.height = 65535;
  viewport.device_px_width = 1920;
  viewport.device_px_height = 1080;
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeViewport(viewport))), Status::Ok);
  protocol::Bye bye;
  bye.code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::Internal));
  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeBye(bye))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(viewports, 1);
  CHECK(session.peer_bye());
  CHECK_EQ(session.phase(), SessionPhase::Closed);
}

// 摄像头族（schema_rev 21）：start 必须被分派到被控端的处理器，且回一条 camera_state。
//
// 守的是「判别键」这一层：camera_start 与 camera_stop 都带 camera_id，start 靠
// width/height/fps/kbps 区分。判反了的表现是「点了开摄像头，宿主以为是在关摄像头」，
// 而两边日志都只有一行状态，看起来像用户操作失误。
TEST(peer_session_camera_start_dispatched_and_state_returned) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSession host(*pair.b, clock, PeerSessionConfig{});
  PeerSession client(*pair.a, clock, PeerSessionConfig{});
  host.ActivateLegacy();
  client.ActivateLegacy();

  bool host_called = false;
  std::string seen_camera_id;
  host.SetCameraStartHandler([&](const protocol::CameraStart& request, protocol::CameraState* response) {
    host_called = true;
    seen_camera_id = request.camera_id;
    response->state = protocol::CameraStreamState::Streaming;
    response->camera_id = request.camera_id;
    response->width = 640;
    response->height = 480;
    response->fps = 15;
    response->kbps = 800;
  });

  bool client_saw_state = false;
  protocol::CameraStreamState client_state = protocol::CameraStreamState::Stopped;
  client.SetCameraStateHandler([&](const protocol::CameraState& state) {
    client_saw_state = true;
    client_state = state.state;
  });

  protocol::CameraStart request{};
  request.camera_id = "cam-1";
  request.width = 640;
  request.height = 480;
  request.fps = 15;
  request.kbps = 800;
  CHECK_EQ(client.SendCameraStart(request), Status::Ok);

  for (int step = 0; step < 4; ++step) {
    (void)client.Pump();
    (void)host.Pump();
  }

  CHECK(host_called);
  CHECK_EQ(seen_camera_id, std::string("cam-1"));
  CHECK(client_saw_state);
  CHECK_EQ(static_cast<int>(client_state), static_cast<int>(protocol::CameraStreamState::Streaming));
  CHECK_EQ(host.camera_requests_handled(), static_cast<std::uint64_t>(1));
}

// camera_stop 与 start 的判别互斥：带 camera_id 但没有任何期望值时，必须是 stop。
TEST(peer_session_camera_stop_not_mistaken_for_start) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSession host(*pair.b, clock, PeerSessionConfig{});
  PeerSession client(*pair.a, clock, PeerSessionConfig{});
  host.ActivateLegacy();
  client.ActivateLegacy();

  bool start_called = false;
  bool stop_called = false;
  host.SetCameraStartHandler([&](const protocol::CameraStart&, protocol::CameraState* response) {
    start_called = true;
    response->state = protocol::CameraStreamState::Streaming;
    response->camera_id = "x";
  });
  host.SetCameraStopHandler([&](const protocol::CameraStop&, protocol::CameraState* response) {
    stop_called = true;
    response->state = protocol::CameraStreamState::Stopped;
  });

  protocol::CameraStop stop{};
  stop.camera_id = "cam-1";
  stop.detail = "test";
  CHECK_EQ(client.SendCameraStop(stop), Status::Ok);
  for (int step = 0; step < 4; ++step) {
    (void)client.Pump();
    (void)host.Pump();
  }
  CHECK(stop_called);
  CHECK(!start_called);
}

// 未授权路径：宿主处理器把状态填成 denied，客户端必须原样看到（不是超时、不是静默）。
TEST(peer_session_camera_denied_reaches_client) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSession host(*pair.b, clock, PeerSessionConfig{});
  PeerSession client(*pair.a, clock, PeerSessionConfig{});
  host.ActivateLegacy();
  client.ActivateLegacy();

  host.SetCameraStartHandler([&](const protocol::CameraStart&, protocol::CameraState* response) {
    response->state = protocol::CameraStreamState::Denied;
    response->camera_id = "cam-1";
    response->error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::CameraDenied));
  });

  std::string client_error;
  bool client_saw = false;
  client.SetCameraStateHandler([&](const protocol::CameraState& state) {
    client_saw = true;
    client_error = state.error_code;
  });

  protocol::CameraStart request{};
  request.camera_id = "cam-1";
  CHECK_EQ(client.SendCameraStart(request), Status::Ok);
  for (int step = 0; step < 4; ++step) {
    (void)client.Pump();
    (void)host.Pump();
  }
  CHECK(client_saw);
  CHECK_EQ(client_error, std::string("CAMERA_DENIED"));
}

// 被控端外放静音（schema_rev 29，COL-255）：一次完整的请求 → 回包走**真**编码/判别。
// 主判据是回包里的 muted 与处理器回读的值一致、且**不等于**请求 —— 回显请求就是本功能
// 最坏的错法（界面已静音、房间里还在响），而只有把两者刻意做成相反才抓得住它。
TEST(peer_session_host_audio_round_trip_reports_host_truth) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  PeerSessionConfig client_config;
  client_config.auto_active = true;
  client_config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, client_config);

  int handled = 0;
  host.SetHostAudioHandler([&handled](const protocol::HostAudio& request,
                                      protocol::HostAudioState* state) {
    ++handled;
    state->seq = request.seq;
    state->ok = true;
    state->muted = false;  // 回读：设备其实没静下来
  });

  bool got = false;
  protocol::HostAudioState seen{};
  client.SetHostAudioStateHandler([&got, &seen](const protocol::HostAudioState& state) {
    got = true;
    seen = state;
  });

  protocol::HostAudio request{};
  request.action = protocol::HostAudioAction::Mute;
  request.seq = 21;
  CHECK_EQ(client.SendHostAudio(request), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  pair.b->Tick(0);
  CHECK_EQ(client.Pump(), Status::Ok);

  CHECK_EQ(handled, 1);
  CHECK(got);
  CHECK_EQ(seen.seq, static_cast<std::uint32_t>(21));
  CHECK(seen.ok);
  CHECK(!seen.muted);
}

// 没有后端时必须**如实回不支持**：回 ok=true 会让主控端的按钮变灰，而房间里还在响。
// 这条与上一条的差别只在错误码 —— 用户看到的是"被控端不支持"而不是"操作失败"。
TEST(peer_session_host_audio_without_backend_replies_unsupported) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  PeerSessionConfig client_config;
  client_config.auto_active = true;
  client_config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, client_config);

  bool got = false;
  protocol::HostAudioState seen{};
  client.SetHostAudioStateHandler([&got, &seen](const protocol::HostAudioState& state) {
    got = true;
    seen = state;
  });

  protocol::HostAudio request{};
  request.action = protocol::HostAudioAction::Unmute;
  request.seq = 22;
  CHECK_EQ(client.SendHostAudio(request), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  pair.b->Tick(0);
  CHECK_EQ(client.Pump(), Status::Ok);

  CHECK(got);
  CHECK(!seen.ok);
  CHECK(!seen.muted);
  CHECK_EQ(seen.seq, static_cast<std::uint32_t>(22));
  CHECK_EQ(seen.error_code, std::string("HOST_AUDIO_UNSUPPORTED"));
}

// 文件管理器（schema_rev 30，NYCD-234）：file_list 的请求/应答走**真**编码 + 结构判别。
// 判据用应答里的 path/root/entries 三个字段：它们分别证明"列的是哪个目录""根在哪"
// "内容回来了"，只看"收到了什么"会让一条空应答也算通过。
TEST(peer_session_file_list_round_trip_returns_entries) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  PeerSessionConfig client_config;
  client_config.auto_active = true;
  client_config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, client_config);

  int handled = 0;
  host.SetFileListHandler(
      [&handled](const protocol::FileList& request, protocol::FileList* response) {
        ++handled;
        response->path = request.path;
        response->root = "C:/Users/tester";
        protocol::FileEntry dir{};
        dir.name = "docs";
        dir.is_dir = true;
        protocol::FileEntry file{};
        file.name = "notes.txt";
        file.size = 42;
        response->entries = {dir, file};
      });

  bool got = false;
  protocol::FileList seen{};
  client.SetFileListResponseHandler([&got, &seen](const protocol::FileList& response) {
    got = true;
    seen = response;
  });

  protocol::FileList request{};
  request.path = "sub";
  CHECK_EQ(client.SendFileList(request), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  pair.b->Tick(0);
  CHECK_EQ(client.Pump(), Status::Ok);

  CHECK_EQ(handled, 1);
  CHECK(got);
  CHECK_EQ(seen.path, std::string("sub"));
  CHECK_EQ(seen.root, std::string("C:/Users/tester"));
  CHECK_EQ(seen.entries.size(), static_cast<std::size_t>(2));
  if (seen.entries.size() == 2) {
    CHECK(seen.entries[0].is_dir);
    CHECK_EQ(seen.entries[1].name, std::string("notes.txt"));
    CHECK_EQ(seen.entries[1].size, static_cast<std::uint64_t>(42));
  }
  // 应答不是请求：同一台主机收到自己的应答时不能再当成一次新请求（处理器计数必须还是 1）。
  CHECK_EQ(host.file_list_requests_handled(), static_cast<std::uint64_t>(1));
}

// 没有处理器（宿主没接浏览功能）时**如实回 FILE_DENIED**：静默丢弃会让界面一直转圈，
// 而 Ok 会让客户端以为"这个目录是空的"。
TEST(peer_session_file_list_without_handler_reports_denied) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  PeerSessionConfig client_config;
  client_config.auto_active = true;
  client_config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, client_config);

  bool got = false;
  protocol::FileList seen{};
  client.SetFileListResponseHandler([&got, &seen](const protocol::FileList& response) {
    got = true;
    seen = response;
  });

  protocol::FileList request{};
  request.path = ".";
  CHECK_EQ(client.SendFileList(request), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  pair.b->Tick(0);
  CHECK_EQ(client.Pump(), Status::Ok);

  CHECK(got);
  CHECK(seen.entries.empty());
  CHECK_EQ(seen.path, std::string("."));
  CHECK_EQ(seen.error_code, std::string("FILE_DENIED"));
}

// file_get：失败时回一条带 error_code 的应答；**成功时不回** —— 那条 file_offer 才是应答。
// 这条差异必须在线上验：多回一条空包会让客户端收到第三种状态（无错误、无传输）。
TEST(peer_session_file_get_replies_only_on_failure) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  PeerSessionConfig client_config;
  client_config.auto_active = true;
  client_config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, client_config);

  host.SetFileGetHandler([](const protocol::FileGet& request, protocol::FileGet* response) {
    if (request.path == "docs") {
      response->error_code = "FILE_IS_DIRECTORY";
      response->message = "is a directory";
    }
    // 其他路径：不填错误 = 成功（真实实现这里已经起了 file_offer）。
  });

  int failures = 0;
  protocol::FileGet failure{};
  client.SetFileGetResponseHandler([&failures, &failure](const protocol::FileGet& reply) {
    ++failures;
    failure = reply;
  });

  protocol::FileGet dir_request{};
  dir_request.path = "docs";
  CHECK_EQ(client.SendFileGet(dir_request), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  pair.b->Tick(0);
  CHECK_EQ(client.Pump(), Status::Ok);
  CHECK_EQ(failures, 1);
  CHECK_EQ(failure.error_code, std::string("FILE_IS_DIRECTORY"));
  CHECK_EQ(failure.path, std::string("docs"));

  // 成功路径：请求到达了处理器（计数 +1），但线上不应出现第二条应答。
  protocol::FileGet ok_request{};
  ok_request.path = "notes.txt";
  ok_request.offset = 1024;
  CHECK_EQ(client.SendFileGet(ok_request), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  pair.b->Tick(0);
  CHECK_EQ(client.Pump(), Status::Ok);
  CHECK_EQ(host.file_get_requests_handled(), static_cast<std::uint64_t>(2));
  CHECK_EQ(failures, 1);
}


// 文件管理器的写操作（schema_rev 31，NYCD-264）：请求/应答走真编码 + 结构判别。
//
// 这条用例盯三件事，任一件坏了都会在线上表现为"点了没反应"或"执行了两次"：
//   1. 每条写请求都到达宿主处理器，且应答回到客户端；
//   2. 宿主收到自己的应答时**不再执行一次**（reply=true 必须被消费掉）；
//   3. file_rename（path+name）不被浏览族的判据读成一次列目录请求。
TEST(peer_session_file_ops_round_trip) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  PeerSessionConfig client_config;
  client_config.auto_active = true;
  client_config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, client_config);

  int mkdir_handled = 0;
  int delete_handled = 0;
  int move_handled = 0;
  int rename_handled = 0;
  int stat_handled = 0;
  int copy_handled = 0;
  int list_handled = 0;

  host.SetFileMkdirHandler([&mkdir_handled](const protocol::FileMkdir& request,
                                            protocol::FileMkdir* response) {
    ++mkdir_handled;
    response->ok = true;
    response->path = request.path;
  });
  host.SetFileDeleteHandler([&delete_handled](const protocol::FileDelete& request,
                                              protocol::FileDelete* response) {
    ++delete_handled;
    response->ok = true;
    response->path = request.path;
    response->permanent = true;
  });
  host.SetFileMoveHandler([&move_handled](const protocol::FileMove& request,
                                          protocol::FileMove* response) {
    ++move_handled;
    response->ok = true;
    response->from = request.from;
    response->to = request.to;
    response->mode = protocol::FileMoveMode::CopyDelete;
  });
  host.SetFileRenameHandler([&rename_handled](const protocol::FileRename& request,
                                              protocol::FileRename* response) {
    ++rename_handled;
    response->ok = true;
    response->path = request.path;
    response->new_path = "renamed.txt";
  });
  host.SetFileStatHandler([&stat_handled](const protocol::FileStat& request,
                                          protocol::FileStat* response) {
    ++stat_handled;
    response->ok = true;
    protocol::FileStatEntry entry{};
    entry.path = request.paths.empty() ? std::string() : request.paths[0];
    entry.exists = true;
    response->stats = {entry};
  });
  host.SetFileCopyStartHandler([&copy_handled](const protocol::FileCopyStart& request,
                                               protocol::FileCopyStart* response) {
    ++copy_handled;
    response->ok = true;
    response->copy_id = request.copy_id;
    response->sources = request.sources;
    response->dest_dir = request.dest_dir;
  });
  host.SetFileListHandler([&list_handled](const protocol::FileList&,
                                          protocol::FileList*) { ++list_handled; });

  auto tick = [&pair, &host, &client]() {
    pair.a->Tick(0);
    CHECK_EQ(host.Pump(), Status::Ok);
    pair.b->Tick(0);
    CHECK_EQ(client.Pump(), Status::Ok);
  };

  bool mkdir_ok = false;
  client.SetFileMkdirResponseHandler([&mkdir_ok](const protocol::FileMkdir& response) {
    mkdir_ok = response.ok && response.reply && response.path == "newdir";
  });
  protocol::FileMkdir mkdir{};
  mkdir.path = "newdir";
  mkdir.parents = true;
  CHECK_EQ(client.SendFileMkdir(mkdir), Status::Ok);
  tick();
  CHECK_EQ(mkdir_handled, 1);  // 应答没有被当成第二次请求
  CHECK(mkdir_ok);

  bool delete_ok = false;
  client.SetFileDeleteResponseHandler([&delete_ok](const protocol::FileDelete& response) {
    delete_ok = response.ok && response.reply && response.permanent;
  });
  protocol::FileDelete remove{};
  remove.path = "gone.txt";
  remove.recursive = false;
  remove.permanent = true;
  CHECK_EQ(client.SendFileDelete(remove), Status::Ok);
  tick();
  CHECK_EQ(delete_handled, 1);
  CHECK(delete_ok);

  bool move_ok = false;
  client.SetFileMoveResponseHandler([&move_ok](const protocol::FileMove& response) {
    move_ok = response.ok && response.mode == protocol::FileMoveMode::CopyDelete;
  });
  protocol::FileMove move{};
  move.from = "a.txt";
  move.to = "sub/a.txt";
  CHECK_EQ(client.SendFileMove(move), Status::Ok);
  tick();
  CHECK_EQ(move_handled, 1);
  CHECK(move_ok);

  bool rename_ok = false;
  client.SetFileRenameResponseHandler([&rename_ok](const protocol::FileRename& response) {
    rename_ok = response.ok && response.new_path == "renamed.txt";
  });
  protocol::FileRename rename{};
  rename.path = "old.txt";
  rename.name = "renamed.txt";
  CHECK_EQ(client.SendFileRename(rename), Status::Ok);
  tick();
  CHECK_EQ(rename_handled, 1);
  CHECK_EQ(list_handled, 0);  // path+name 是改名，不是列目录
  CHECK(rename_ok);

  bool stat_ok = false;
  client.SetFileStatResponseHandler([&stat_ok](const protocol::FileStat& response) {
    stat_ok = response.ok && response.stats.size() == 1 &&
              response.stats[0].path == "a.txt" && response.stats[0].exists;
  });
  protocol::FileStat stat{};
  stat.paths = {"a.txt"};
  CHECK_EQ(client.SendFileStat(stat), Status::Ok);
  tick();
  CHECK_EQ(stat_handled, 1);
  CHECK(stat_ok);

  bool copy_ok = false;
  client.SetFileCopyStartResponseHandler(
      [&copy_ok](const protocol::FileCopyStart& response) {
        copy_ok = response.ok && response.copy_id == "copy-42";
      });
  protocol::FileCopyStart copy{};
  copy.copy_id = "copy-42";
  copy.sources = {"docs"};
  copy.dest_dir = "backup";
  copy.recursive = true;
  CHECK_EQ(client.SendFileCopyStart(copy), Status::Ok);
  tick();
  CHECK_EQ(copy_handled, 1);
  CHECK(copy_ok);

  // 进度与结束是 server_to_client：宿主的发送入口与客户端的只读回调必须对上。
  bool progress_ok = false;
  bool done_ok = false;
  client.SetFileCopyProgressHandler([&progress_ok](const protocol::FileCopyProgress& progress) {
    progress_ok = progress.copy_id == "copy-42" && progress.entries_done == 3 &&
                  progress.entries_total == 10 && progress.current == "docs/a.txt";
  });
  client.SetFileCopyDoneHandler([&done_ok](const protocol::FileCopyDone& done) {
    done_ok = done.copy_id == "copy-42" && done.partial && !done.ok &&
              done.failures.size() == 1 &&
              done.failures[0].error_code == "FILE_ACCESS_DENIED";
  });
  protocol::FileCopyProgress progress{};
  progress.copy_id = "copy-42";
  progress.entries_done = 3;
  progress.entries_total = 10;
  progress.bytes_done = 4096;
  progress.bytes_total = 8192;
  progress.current = "docs/a.txt";
  progress.failed = 1;
  CHECK_EQ(host.SendFileCopyProgress(progress), Status::Ok);
  tick();
  CHECK(progress_ok);

  protocol::FileCopyDone done{};
  done.copy_id = "copy-42";
  done.ok = false;
  done.partial = true;
  done.entries_done = 10;
  done.entries_total = 10;
  done.failures = {protocol::FileOpFailure{"docs/b.txt", "FILE_ACCESS_DENIED", "denied"}};
  CHECK_EQ(host.SendFileCopyDone(done), Status::Ok);
  tick();
  CHECK(done_ok);
}

// R-06：文件族解码失败必须留下**可检索**的一行，而不只是 `dropped_messages_` 加一。
//
// 为什么要这条：#79（FileOpsMsg 漏 `ok`）现场两端日志都干净，能拿到的只有"客户端超时"，
// 排障只能靠读代码猜。这里喂的就是那条畸形消息——缺 `ok` 的 mkdir。
//
// 断言分两半（缺一不可）：
//   * 进程内：`dropped_messages()` 加一（计数器仍然诚实地记着"丢了一条"）；
//   * 进程外：stdout 里真的出现 `file_op_dropped kind=mkdir … keys=path,parents,reply`。
//     后半只能用 stdout 抓（日志就是 printf），见报告里的复跑命令：
//     `nycdesk_tests.exe --filter=peer_session_file_op_drop_logged > drop.log`
TEST(peer_session_file_op_drop_logged) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  // 故意缺 ok，且 path 里放一个"看起来像秘密"的值：日志只许出现键名，不许出现它。
  // 这段 JSON 必须**真的能解析**（夹具自己先断言），否则测到的只是"语法错也被丢了"——
  // 那与"缺必填键"是两条不同的分支（后者才该打 file_op_dropped）。
  const std::string bad_mkdir =
      R"({"path":"/srv/secret/private-notes.txt","parents":false,"reply":false})";
  json::Value parsed;
  CHECK(IsOk(json::Parse(bad_mkdir, &parsed)));
  CHECK_EQ(protocol::ClassifyFileOpMessage(parsed), protocol::FileOpKind::Mkdir);
  CHECK_EQ(pair.a->SendMessage(SpanOf(bad_mkdir)), Status::Ok);
  pair.a->Tick(clock.NowUs() / 1000u);
  host.Pump();

  CHECK_EQ(host.dropped_messages(), 1u);
  // 坏消息被丢之后会话必须还活着：这条判据防的是"把 drop 写成 close"。
  CHECK_EQ(host.phase(), SessionPhase::Active);

  // 同一窗口内再丢一条：计数器继续加（限速只压日志，不许压计数）。
  CHECK_EQ(pair.a->SendMessage(SpanOf(bad_mkdir)), Status::Ok);
  pair.a->Tick(clock.NowUs() / 1000u);
  host.Pump();
  CHECK_EQ(host.dropped_messages(), 2u);
}

// 解锁服务主控端入口（v1.35 / schema_rev 14）：client.SendUnlockServiceGet/Set →
// host handler → unlock_service_state → client handler。
// 判据：get 回 running=true/available=false（服务在跑但无交互会话），set 回 SCM 真值
// running=false（权限不足导致启动失败）；两条都走状态分支，不被当成未知消息。
TEST(peer_session_unlock_service_client_round_trip_reports_state) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  PeerSessionConfig client_config;
  client_config.auto_active = true;
  client_config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, client_config);

  int handled = 0;
  bool seen_set = false;
  bool seen_enabled = false;
  host.SetUnlockServiceHandler([&](bool set, bool enabled, protocol::UnlockServiceState* state) {
    ++handled;
    seen_set = set;
    seen_enabled = enabled;
    state->action = protocol::ControlAction::UnlockServiceState;
    if (set) {
      state->running = false;
      state->available = false;
      state->reason = "需要管理员权限才能启动（安装时未授予该账户权限）";
    } else {
      state->running = true;
      state->available = false;
      state->reason = "远程解锁服务在运行，但当前没有交互会话（无人登录）";
    }
  });

  int got = 0;
  protocol::UnlockServiceState seen{};
  client.SetUnlockServiceStateHandler([&](const protocol::UnlockServiceState& state) {
    ++got;
    seen = state;
  });

  protocol::UnlockServiceGet get_request{};
  get_request.action = protocol::ControlAction::UnlockServiceGet;
  get_request.seq = 51;
  CHECK_EQ(client.SendUnlockServiceGet(get_request), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  pair.b->Tick(0);
  CHECK_EQ(client.Pump(), Status::Ok);
  CHECK_EQ(handled, 1);
  CHECK(!seen_set);
  CHECK_EQ(got, 1);
  CHECK_EQ(seen.seq, static_cast<std::uint32_t>(51));
  CHECK(seen.running);
  CHECK(!seen.available);
  CHECK_EQ(seen.reason, std::string("远程解锁服务在运行，但当前没有交互会话（无人登录）"));

  protocol::UnlockServiceSet set_request{};
  set_request.action = protocol::ControlAction::UnlockServiceSet;
  set_request.seq = 52;
  set_request.enabled = true;
  CHECK_EQ(client.SendUnlockServiceSet(set_request), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  pair.b->Tick(0);
  CHECK_EQ(client.Pump(), Status::Ok);
  CHECK_EQ(handled, 2);
  CHECK(seen_set);
  CHECK(seen_enabled);
  CHECK_EQ(got, 2);
  CHECK_EQ(seen.seq, static_cast<std::uint32_t>(52));
  CHECK(!seen.running);
  CHECK(!seen.available);
  CHECK_EQ(client.control_acks_received(), static_cast<std::uint64_t>(2));
  CHECK_EQ(client.unsupported_messages(), static_cast<std::uint64_t>(0));
  CHECK_EQ(client.dropped_messages(), static_cast<std::uint64_t>(0));
}

// 远程解锁主控端入口（v1.36 / schema_rev 14）：client.SendUnlock → host handler →
// unlock_ack → client handler。判据：ack 的错误码与 message 原样到达，且不被当成
// 未知消息回 VERSION_UNSUPPORTED。
TEST(peer_session_unlock_client_round_trip_reports_ack) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  PeerSessionConfig client_config;
  client_config.auto_active = true;
  client_config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, client_config);

  int handled = 0;
  host.SetUnlockHandler([&handled](const protocol::Unlock& request, protocol::UnlockAck* ack) {
    ++handled;
    CHECK_EQ(request.seq, static_cast<std::uint32_t>(8));
    CHECK_EQ(request.password, std::string("hunter2-nycd471"));
    ack->action = protocol::ControlAction::Unlock;
    ack->seq = request.seq;
    ack->ok = false;
    ack->error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::UnlockWrongPassword));
    ack->message = "rejected by host";
  });

  bool got = false;
  protocol::UnlockAck seen{};
  client.SetUnlockAckHandler([&got, &seen](const protocol::UnlockAck& ack) {
    got = true;
    seen = ack;
  });

  protocol::Unlock request{};
  request.action = protocol::ControlAction::Unlock;
  request.seq = 8;
  request.password = "hunter2-nycd471";
  CHECK_EQ(client.SendUnlock(request), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  pair.b->Tick(0);
  CHECK_EQ(client.Pump(), Status::Ok);

  CHECK_EQ(handled, 1);
  CHECK(got);
  CHECK_EQ(seen.seq, static_cast<std::uint32_t>(8));
  CHECK(!seen.ok);
  CHECK_EQ(seen.error_code, std::string("UNLOCK_WRONG_PASSWORD"));
  CHECK_EQ(seen.message, std::string("rejected by host"));
  CHECK_EQ(client.control_acks_received(), static_cast<std::uint64_t>(1));
  CHECK_EQ(client.unsupported_messages(), static_cast<std::uint64_t>(0));
  CHECK_EQ(client.dropped_messages(), static_cast<std::uint64_t>(0));
}

// SendUnlock 必须绕过 SendQueue 直发：队列会把 payload 拷进节点且析构不擦，口令会滞留。
// 正例：装了 SendQueue 的客户端发 unlock，不 Pump 队列也能到达宿主；负对照：同一条通道上
// 走 SendPayload 的 unlock_service_get 会被队列拦住，直到 Pump 队列才到达。
TEST(peer_session_send_unlock_bypasses_send_queue) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig host_config;
  host_config.auto_active = true;
  host_config.local_role = protocol::Role::Host;
  PeerSession host(*pair.b, clock, host_config);

  PeerSessionConfig client_config;
  client_config.auto_active = true;
  client_config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, client_config);
  transport::SendQueue queue(*pair.a, clock);
  client.SetSendQueue(&queue);

  int unlock_handled = 0;
  host.SetUnlockHandler([&unlock_handled](const protocol::Unlock& request,
                                          protocol::UnlockAck* ack) {
    ++unlock_handled;
    ack->action = protocol::ControlAction::Unlock;
    ack->seq = request.seq;
    ack->ok = true;
  });
  protocol::Unlock unlock{};
  unlock.action = protocol::ControlAction::Unlock;
  unlock.seq = 9;
  unlock.password = "hunter2-nycd471";
  CHECK_EQ(client.SendUnlock(unlock), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  CHECK_EQ(unlock_handled, 1);
  CHECK_EQ(queue.stats().reliable.messages_enqueued, std::uint64_t{0});

  // 负对照：走 SendPayload 的 session.input 会进队列，不 Pump 队列就不发出。
  int input_handled = 0;
  host.SetInputHandler([&input_handled](const protocol::Input&, const std::string&) {
    ++input_handled;
    return Status::Ok;
  });
  protocol::Input input{};
  input.kind = protocol::InputKind::Key;
  input.seq = 1;
  input.scan_code = 0x1E;
  input.down = true;
  CHECK_EQ(client.SendInput(input), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  CHECK_EQ(input_handled, 0);
  CHECK_EQ(queue.Pump(), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(host.Pump(), Status::Ok);
  CHECK_EQ(input_handled, 1);
}

TEST(peer_session_send_unlock_requires_active) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = false;
  config.local_role = protocol::Role::Client;
  PeerSession client(*pair.a, clock, config);
  protocol::Unlock request{};
  request.action = protocol::ControlAction::Unlock;
  request.seq = 1;
  request.password = "pw";
  CHECK_EQ(client.SendUnlock(request), Status::InvalidArgument);
}
