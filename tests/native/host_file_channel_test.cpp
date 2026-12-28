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

#include "nycdesk/common/clock.hpp"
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
#include "nycdesk/session/file_manager.hpp"

namespace {

namespace fsys = std::filesystem;

using nycdesk::Status;
using nycdesk::IsOk;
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
  const fsys::path source = dir.root / "payload.bin";
  const std::vector<std::uint8_t> bytes = nycdesk_test::BytePattern(256u * 1024u, 0x5A);
  nycdesk_test::WriteBytes(source, bytes);
  const fsys::path host_recv = dir.root / "host-recv";
  const fsys::path client_recv = dir.root / "client-recv";
  std::error_code error;
  fsys::create_directories(host_recv, error);
  fsys::create_directories(client_recv, error);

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
          const fsys::path received_path = client_recv / "payload.bin";
          received = WaitUntil(
              [&]() {
                (void)session.Pump();
                return fsys::exists(received_path);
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
  const fsys::path host_recv = dir.root / "host_recv";
  const fsys::path client_recv = dir.root / "client_recv";
  std::error_code error;
  fsys::create_directories(host_recv, error);
  fsys::create_directories(client_recv, error);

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

// PR-2 复核 medium 3：空闲睡眠把宿主循环拉到 ~15.6ms 一拍，而 PumpCopy 每拍只给 2ms
// 预算 → 复制占空比 ~12.8%。这里用真宿主 + 真会话复制 32MiB，并与同机同预算的紧循环
// 基线比较：修复后宿主复制约 2x 基线（会话循环开销），修复前约 8x 慢，必红。
TEST(host_file_copy_throughput_not_starved_by_idle_sleep) {
  ScratchDirectory dir("host-copy-throughput");
  CHECK(dir.ok);
  const std::uint64_t kCopyBytes = 32ull * 1024ull * 1024ull;
  const fsys::path source = dir.root / "big.bin";
  const std::vector<std::uint8_t> bytes = nycdesk_test::BytePattern(kCopyBytes, 0x3C);
  nycdesk_test::WriteBytes(source, bytes);
  const fsys::path dest = dir.root / "dest";
  const fsys::path baseline_dest = dir.root / "dest-baseline";
  std::error_code error;
  fsys::create_directories(dest, error);
  fsys::create_directories(baseline_dest, error);

  // 基线：同一个 FileManager、同一条 PumpCopy（每拍 2ms 预算），只是没有会话循环与睡眠。
  nycdesk::session::FileManager baseline(dir.utf8(), true);
  nycdesk::protocol::FileCopyStart base_request{};
  base_request.copy_id = "baseline";
  base_request.sources = {"big.bin"};
  base_request.dest_dir = "dest-baseline";
  base_request.recursive = false;
  base_request.conflict = nycdesk::protocol::FileConflictPolicy::Overwrite;
  nycdesk::protocol::FileCopyStart base_response{};
  CHECK(baseline.OnCopyStart(base_request, &base_response));
  CHECK(base_response.ok);
  bool base_done = false;
  std::uint64_t base_now_ms = 0;
  const std::uint64_t base_started_us = nycdesk::MonotonicUs();
  for (int round = 0; round < 200000 && baseline.copy_active(); ++round) {
    base_now_ms += 1;
    baseline.PumpCopy(
        base_now_ms, 2000,
        [](const nycdesk::protocol::FileCopyProgress&) {},
        [&base_done](const nycdesk::protocol::FileCopyDone&) { base_done = true; });
  }
  const std::uint64_t base_elapsed_us = nycdesk::MonotonicUs() - base_started_us;
  CHECK(base_done);
  CHECK(!baseline.copy_active());
  CHECK(fsys::exists(baseline_dest / "big.bin"));
  CHECK_EQ(fsys::file_size(baseline_dest / "big.bin"), kCopyBytes);

  HostConfig config;
  config.require_code = kPairCode;
  config.echo_only = true;
  config.allow_file_transfer = true;
  config.file_browse_root = dir.utf8();
  config.file_recv_dir = (dir.root / "recv").u8string();
  config.file_port = 0;
  config.host_stall_exit_ms = 0;
  InProcessHost host;
  CHECK(host.Start(config));
  CHECK(host.Handshake(kPairCode));
  PeerSessionConfig client_config;
  client_config.local_role = nycdesk::protocol::Role::Client;
  client_config.auto_active = true;
  PeerSession session(*host.channel(), host.clock(), client_config);
  bool accepted = false;
  bool done = false;
  nycdesk::protocol::FileCopyDone done_msg{};
  session.SetFileCopyStartResponseHandler([&](const nycdesk::protocol::FileCopyStart& response) {
    accepted = response.ok;
  });
  session.SetFileCopyDoneHandler([&](const nycdesk::protocol::FileCopyDone& value) {
    done_msg = value;
    done = true;
  });
  nycdesk::protocol::FileCopyStart request{};
  request.copy_id = "copy-big";
  request.sources = {"big.bin"};
  request.dest_dir = "dest";
  request.recursive = false;
  request.conflict = nycdesk::protocol::FileConflictPolicy::Overwrite;
  const std::uint64_t host_started_us = nycdesk::MonotonicUs();
  CHECK(IsOk(session.SendFileCopyStart(request)));
  const bool finished = WaitUntil(
      [&]() {
        (void)session.Pump();
        return done;
      },
      30000);
  const std::uint64_t host_elapsed_us = nycdesk::MonotonicUs() - host_started_us;
  host.Stop();

  CHECK(finished);
  CHECK(accepted);
  CHECK(done);
  CHECK(done_msg.ok);
  CHECK_EQ(done_msg.bytes_done, kCopyBytes);
  const fsys::path copied = dest / "big.bin";
  CHECK(fsys::exists(copied));
  CHECK_EQ(fsys::file_size(copied), kCopyBytes);
  CHECK(nycdesk_test::ReadBytes(copied) == bytes);

  const double base_mb_s = static_cast<double>(kCopyBytes) / (1024.0 * 1024.0) /
                           (static_cast<double>(base_elapsed_us) / 1e6);
  const double host_mb_s = static_cast<double>(kCopyBytes) / (1024.0 * 1024.0) /
                           (static_cast<double>(host_elapsed_us) / 1e6);
  std::printf(
      "  copy_throughput bytes=%llu baseline_ms=%.1f baseline_mb_s=%.1f host_ms=%.1f "
      "host_mb_s=%.1f\n",
      static_cast<unsigned long long>(kCopyBytes),
      static_cast<double>(base_elapsed_us) / 1000.0, base_mb_s,
      static_cast<double>(host_elapsed_us) / 1000.0, host_mb_s);
  // 宿主复制不许被空闲睡眠压到 ~12.8% 占空比：相对同机同预算的紧循环基线，
  // 修复后实测 ~2x（会话循环本身的开销），修复前 ~8x。阈值取 4x + 50ms：
  // 修复后留 ~3x 余量，修复前必红（实测 176-190ms vs 阈值 131-148ms）。
  CHECK(host_elapsed_us <= base_elapsed_us * 4 + 50000ull);
}
