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
