// 宿主 --send-file 走独立文件通道的收口（NYCD-349 S-05）。
//
// 旧实现里 file_send_finished/file_send_ok 只由会话内 file_sender 的结果回调更新，
// 走 file_server->RequestSend 时永远不置位：宿主进程不退出，退出码还会是 IoError。
// 这里跑真 RunHost + 真回环文件通道，断言文件送达、宿主返回 Ok、日志是 file_channel_send_done。

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "byte_pattern.hpp"
#include "file_io.hpp"
#include "fs_test_support.hpp"
#include "host_log_line.hpp"
#include "inproc_host_probe.hpp"
#include "mini_test.hpp"
#include "poll_until.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/session/file_channel.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "stdout_capture.hpp"

namespace {

namespace fs = std::filesystem;

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::protocol::FileChannel;
using nycdesk::session::FileChannelClient;
using nycdesk::session::FileChannelClientConfig;
using nycdesk::session::HostConfig;
using nycdesk::session::PeerSession;
using nycdesk::session::PeerSessionConfig;
using nycdesk::test::HasLine;
using nycdesk::test::InProcessHost;
using nycdesk::test::ScratchDirectory;
using nycdesk::test::StdoutCapture;
using nycdesk::test::TempLogPath;
using nycdesk::test::WaitUntil;

constexpr const char* kPairCode = "360360";

}  // namespace

TEST(host_send_file_completes_via_file_channel) {
  ScratchDirectory dir("host-send-file-fc");
  CHECK(dir.ok);
  const fs::path source = dir.root / "payload.bin";
  const std::vector<std::uint8_t> bytes = nycdesk_test::BytePattern(256u * 1024u, 0x5A);
  nycdesk_test::WriteBytes(source, bytes);
  const fs::path host_recv = dir.root / "host-recv";
  const fs::path client_recv = dir.root / "client-recv";
  std::error_code error;
  fs::create_directories(host_recv, error);
  fs::create_directories(client_recv, error);

  HostConfig config;
  config.require_code = kPairCode;
  config.echo_only = true;
  config.allow_file_transfer = true;
  config.file_recv_dir = host_recv.u8string();
  config.file_browse_root = dir.utf8();
  config.send_file = source.u8string();
  config.file_port = 0;
  config.host_stall_exit_ms = 0;

  const std::string log_path = TempLogPath("host_send_file_fc");
  StdoutCapture capture(log_path);
  InProcessHost host;
  bool started = false;
  bool handshook = false;
  bool announce_seen = false;
  bool connected = false;
  bool received = false;
  bool host_finished = false;
  Status host_status = Status::Internal;
  FileChannel announce{};
  if (capture.active()) {
    started = host.Start(config);
    handshook = started && host.Handshake(kPairCode);
    if (handshook) {
      PeerSessionConfig client_config;
      client_config.local_role = nycdesk::protocol::Role::Client;
      client_config.auto_active = true;
      PeerSession session(*host.channel(), host.clock(), client_config);
      session.SetFileChannelHandler([&](const FileChannel& value) {
        announce = value;
        announce_seen = true;
      });
      WaitUntil(
          [&]() {
            (void)session.Pump();
            return announce_seen;
          },
          5000);
      if (announce_seen && announce.available && announce.port != 0 && !announce.token.empty()) {
        FileChannelClientConfig file_config;
        file_config.host = "127.0.0.1";
        file_config.port = announce.port;
        file_config.tls.enabled = false;
        file_config.token = announce.token;
        file_config.policy.enabled = true;
        file_config.policy.directory = client_recv.u8string();
        FileChannelClient file_client;
        connected = IsOk(file_client.Start(file_config));
        if (connected) {
          WaitUntil(
              [&]() {
                (void)session.Pump();
                return file_client.connected();
              },
              5000);
          const fs::path received_path = client_recv / "payload.bin";
          received = WaitUntil(
              [&]() {
                (void)session.Pump();
                return fs::exists(received_path);
              },
              10000);
          if (received) {
            received = nycdesk_test::ReadBytes(received_path) == bytes;
          }
          host_finished = WaitUntil([&]() { return host.host_finished(); }, 5000);
          host_status = host.host_status();
        }
        file_client.Stop();
      }
    }
  }
  host.Stop();
  const std::string log = capture.Read();
  std::remove(log_path.c_str());

  CHECK(started);
  CHECK(handshook);
  CHECK(announce_seen);
  CHECK(connected);
  CHECK(received);
  CHECK(host_finished);
  CHECK(host_status == Status::Ok);
  CHECK(HasLine(log, "file_channel_send_done name=payload.bin"));
  CHECK(!HasLine(log, "file_send_done name=payload.bin"));
}
