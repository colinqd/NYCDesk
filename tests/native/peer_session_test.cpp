// PeerSession 反证优先单测：版本拒绝 / 租约门控 / BYE 与断链释放 / 双方向媒体分流。
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "fake_socket.hpp"
#include "mini_test.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/session/peer_session.hpp"

namespace {

using namespace nycdesk;

using protocol::Hello;
using protocol::Input;
using protocol::MediaHeader;
using session::kDirectionClientToHost;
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

protocol::Grant MakeLease(const std::string& direction, const std::string& holder) {
  protocol::Grant lease;
  lease.grant_id = "grant-" + direction;
  lease.direction_hint = direction;
  lease.holder = holder;
  return lease;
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

std::size_t CountAudit(const PeerSession& session, session::GrantAuditKind kind) {
  std::size_t count = 0;
  for (const auto& event : session.grant().audit()) {
    if (event.kind == kind) {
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

TEST(peer_session_input_without_grant_denied) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  config.grant_required = true;
  PeerSession session(*pair.b, clock, config);

  int handled = 0;
  session.SetInputHandler([&handled](const Input&, const std::string&) {
    ++handled;
    return Status::Ok;
  });

  CHECK_EQ(pair.a->SendMessage(
               SpanOf(protocol::EncodeInput(MakeKeyInput(1)))),
           Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(session.input_applied(), static_cast<std::uint64_t>(0));
  CHECK_EQ(session.input_denied(), static_cast<std::uint64_t>(1));
  CHECK_EQ(handled, 0);
  CHECK_EQ(CountAudit(session, session::GrantAuditKind::InputDenied),
           static_cast<std::size_t>(1));
}

TEST(peer_session_input_after_grant_applied) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  config.grant_required = true;
  PeerSession session(*pair.b, clock, config);

  CHECK_EQ(session.grant().Grant(MakeLease(kDirectionClientToHost, "peer"), 0),
           session::GrantOutcome::Ok);

  std::string seen_direction;
  int handled = 0;
  session.SetInputHandler([&handled, &seen_direction](const Input&, const std::string& direction) {
    ++handled;
    seen_direction = direction;
    return Status::Ok;
  });

  CHECK_EQ(pair.a->SendMessage(SpanOf(protocol::EncodeInput(MakeKeyInput(2)))), Status::Ok);
  pair.a->Tick(0);
  CHECK_EQ(session.Pump(), Status::Ok);

  CHECK_EQ(handled, 1);
  CHECK_EQ(session.input_applied(), static_cast<std::uint64_t>(1));
  CHECK_EQ(session.input_denied(), static_cast<std::uint64_t>(0));
  CHECK_EQ(seen_direction, std::string(kDirectionClientToHost));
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

TEST(peer_session_send_input_without_grant_busy) {
  FakeClock clock;
  ConnectedPair pair = MakePair(clock);
  PeerSessionConfig config;
  config.auto_active = true;
  config.local_role = protocol::Role::Host;
  PeerSession session(*pair.b, clock, config);

  CHECK_EQ(session.SendInput(MakeKeyInput(3)), Status::Busy);

  CHECK_EQ(session.grant().Grant(MakeLease(kDirectionHostToClient, "local"), 0),
           session::GrantOutcome::Ok);
  CHECK_EQ(session.SendInput(MakeKeyInput(4)), Status::Ok);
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

  const media::VideoRecvStats* host_stats = session.MediaStats(kDirectionHostToClient);
  const media::VideoRecvStats* client_stats = session.MediaStats(kDirectionClientToHost);
  CHECK(host_stats != nullptr);
  CHECK(client_stats != nullptr);
  CHECK_EQ(host_stats->frames, static_cast<std::uint64_t>(3));
  CHECK_EQ(client_stats->frames, static_cast<std::uint64_t>(3));
  CHECK_EQ(host_stats->dropped, static_cast<std::uint64_t>(0));
  CHECK_EQ(client_stats->dropped, static_cast<std::uint64_t>(0));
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
