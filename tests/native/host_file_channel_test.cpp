// 宿主 --send-file 走独立文件通道的收口（NYCD-349 S-05）。
//
// 旧实现里 file_send_finished/file_send_ok 只由会话内 file_sender 的结果回调更新，
// 走 file_server->RequestSend 时永远不置位：宿主进程不退出，退出码还会是 IoError。
// 这里跑真 RunHost + 真回环文件通道，断言文件送达、宿主返回 Ok、日志是 file_channel_send_done。

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "byte_pattern.hpp"
#include "file_channel_client_support.hpp"
#include "file_io.hpp"
#include "fs_test_support.hpp"
#include "host_log_line.hpp"
#include "inproc_host_probe.hpp"
#include "mini_test.hpp"
#include "poll_until.hpp"
#include "serve_session.hpp"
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
using nycdesk::session::HostConfig;
using nycdesk::session::PeerSession;
using nycdesk::session::PeerSessionConfig;
using nycdesk::session::RunHostServe;
using nycdesk::test::HasLine;
using nycdesk::test::InProcessHost;
using nycdesk::test::MakeLoopbackFileClientConfig;
using nycdesk::test::SendPatternFile;
using nycdesk::test::ScratchDirectory;
using nycdesk::test::ServeSession;
using nycdesk::test::StaleTokenRejected;
using nycdesk::test::StartConnectedFileClient;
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
        FileChannelClient file_client;
        connected = IsOk(file_client.Start(MakeLoopbackFileClientConfig(
            announce.port, announce.token, client_recv.u8string())));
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

// S-01（NYCD-349）：serve 模式两场会话 + 独立文件通道的生命周期。
//
// 旧实现里 RunHost 从不调 FileChannelServer::EndSession()：第一场会话结束后旧文件通道
// 连接仍活着、旧令牌仍有效，下一场会话的文件通道拨号拿到 FILE_CHANNEL_BUSY。这里跑
// 真 RunHostServe + 真 SRP + 真回环文件通道，断言：
//   1. 第一场会话拿到令牌并连上文件通道；
//   2. 会话一结束（不启动第二场），文件通道连接被宿主关闭、旧令牌被拒；
//   3. 第二场会话拿到新令牌（与旧的不同）并能真的传一份文件。
TEST(host_serve_file_channel_ends_session_and_reissues_token) {
  ScratchDirectory dir("host-serve-file-channel");
  CHECK(dir.ok);
  const fs::path host_recv = dir.root / "host_recv";
  const fs::path client_recv = dir.root / "client_recv";
  std::error_code error;
  fs::create_directories(host_recv, error);
  fs::create_directories(client_recv, error);

  const std::uint16_t port = nycdesk::test::ReserveFreePort();
  CHECK(port != 0);
  if (port == 0) {
    return;
  }
  HostConfig config;
  config.port = port;
  config.print_port = false;
  config.echo_only = true;
  config.require_code = kPairCode;
  config.allow_file_transfer = true;
  config.file_recv_dir = host_recv.u8string();
  config.file_browse_root = dir.utf8();
  config.file_port = 0;
  config.host_stall_exit_ms = 0;
  std::atomic<bool> stop{false};
  config.stop_requested = &stop;
  std::atomic<Status> host_status{Status::Internal};
  std::thread host([&config, &host_status]() { host_status.store(RunHostServe(config, true, 2000)); });

  ServeSession first;
  const bool first_open = first.Open(port, kPairCode);
  CHECK(first_open);
  CHECK(first.announce_seen);
  CHECK(first.announce.available);
  CHECK(!first.announce.token.empty());
  const std::string token1 = first.announce.token;
  const std::uint16_t file_port = first.announce.port;

  FileChannelClient client1;
  CHECK(StartConnectedFileClient(client1, file_port, token1, client_recv.u8string()));

  // 结束第一场会话（不启动第二场）：RAII EndSession 必须关掉当前文件通道连接并吊销令牌。
  first.Close();
  CHECK(WaitUntil([&]() { return !client1.connected(); }, 5000));
  client1.Stop();

  // 旧令牌在会话结束后必须被拒（不能跨会话存活）。
  CHECK(StaleTokenRejected(file_port, token1, client_recv.u8string()));

  // 第二场会话：新令牌、新连接、真的传一份文件（不是只连上）。
  ServeSession second;
  const bool second_open = second.Open(port, kPairCode);
  CHECK(second_open);
  CHECK(second.announce_seen);
  CHECK(second.announce.available);
  CHECK(!second.announce.token.empty());
  CHECK(second.announce.token != token1);
  FileChannelClient client2;
  CHECK(StartConnectedFileClient(client2, second.announce.port, second.announce.token,
                                 client_recv.u8string()));
  CHECK(SendPatternFile(client2, dir.root / "second-session.bin", host_recv / "second-session.bin",
                        64u * 1024u, 0x2B));

  client2.Stop();
  second.Close();
  stop.store(true);
  host.join();
  CHECK_EQ(host_status.load(), Status::Ok);
}
