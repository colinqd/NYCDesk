// 连到长驻宿主（RunHostServe）的一条真会话：真 TCP + 真 SRP + 真 PeerSession，
// 等到文件通道公告。host_file_channel_test.cpp 的两场会话用例共用。

#ifndef NYCDESK_TESTS_SERVE_SESSION_HPP_
#define NYCDESK_TESTS_SERVE_SESSION_HPP_

#include <cstdint>
#include <memory>

#include "inproc_host_probe.hpp"
#include "poll_until.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/file_channel.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "nycdesk/session/srp_handshake.hpp"
#include "nycdesk/transport/channel.hpp"

namespace nycdesk {
namespace test {

struct ServeSession {
  SteadyClock clock;
  std::unique_ptr<transport::Channel> channel;
  std::unique_ptr<session::PeerSession> session;
  protocol::FileChannel announce{};
  bool announce_seen{false};

  bool Open(std::uint16_t port, const char* code) {
    channel = DialLoopbackChannel(port, clock);
    if (channel == nullptr) {
      return false;
    }
    if (session::RunClientHandshake(*channel, clock, code, 5000) != session::SrpOutcome::Ok) {
      return false;
    }
    session::PeerSessionConfig client_config;
    client_config.local_role = protocol::Role::Client;
    client_config.auto_active = true;
    session = std::make_unique<session::PeerSession>(*channel, clock, client_config);
    session->SetFileChannelHandler([this](const protocol::FileChannel& value) {
      announce = value;
      announce_seen = true;
    });
    return WaitUntil(
        [this]() {
          (void)session->Pump();
          return announce_seen;
        },
        5000);
  }

  void Close() {
    if (session != nullptr) {
      session->Close();
      session.reset();
    }
    if (channel != nullptr) {
      channel->Close();
      channel.reset();
    }
  }
};

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_SERVE_SESSION_HPP_
