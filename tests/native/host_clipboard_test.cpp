// 宿主侧「拉取对端剪贴板」入口（--pull-clipboard，NYCD-332）。
//
// 手机 → 电脑方向此前只有通知、没有内容：宿主收到 clipboard_notice 只记下来，从不发
// clipboard_get。这里跑**真的** RunHost（真 TCP、真 SRP、真会话循环），客户端用
// PeerSession 发一条通知并应答内容，断言三件事：
//   1. 宿主收到通知后真的发出一条 clipboard_get（seq 与 format 都对）；
//   2. 收到的 clipboard_data 被写进本机剪贴板（假后端收到逐字节相同的文本）；
//   3. 日志里有 clipboard_notice / clipboard_get sent / clipboard_apply 三行证据。

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

#include "fake_clipboard.hpp"
#include "host_log_line.hpp"
#include "inproc_host_probe.hpp"
#include "mini_test.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "stdout_capture.hpp"

namespace {

using nycdesk::protocol::Clipboard;
using nycdesk::protocol::ClipboardFormat;
using nycdesk::protocol::ClipboardGet;
using nycdesk::session::HostConfig;
using nycdesk::session::PeerSession;
using nycdesk::session::PeerSessionConfig;
using nycdesk::test::FakeClipboard;
using nycdesk::test::HasLine;
using nycdesk::test::InProcessHost;
using nycdesk::test::StdoutCapture;
using nycdesk::test::TempLogPath;

constexpr const char* kPairCode = "332332";
constexpr const char* kRemoteText = "NYCD332-clip-text-2026";

}  // namespace

TEST(host_clipboard_pull_requests_and_applies_remote_text) {
  FakeClipboard backend;
  backend.kinds = {nycdesk::session::ClipboardKind::Text};
  backend.text = "host-local";

  HostConfig config;
  config.require_code = kPairCode;
  config.echo_only = true;
  config.clipboard_backend = &backend;
  config.pull_clipboard = true;
  config.host_stall_exit_ms = 0;

  const std::string log_path = TempLogPath("host_clipboard_pull");
  StdoutCapture capture(log_path);
  InProcessHost host;
  const bool started = host.Start(config);
  const bool handshook = started && host.Handshake(config.require_code);

  bool got_get = false;
  ClipboardGet seen_get{};
  if (started && handshook) {
    PeerSessionConfig client_config;
    client_config.local_role = nycdesk::protocol::Role::Client;
    client_config.auto_active = true;
    PeerSession client(*host.channel(), host.clock(), client_config);
    client.SetClipboardGetHandler([&](const ClipboardGet& request) {
      got_get = true;
      seen_get = request;
      nycdesk::protocol::ClipboardData data{};
      data.seq = request.seq;
      data.format = request.format;
      data.offset = 0;
      data.total = static_cast<std::uint32_t>(std::string(kRemoteText).size());
      data.is_final = true;
      data.text = kRemoteText;
      (void)client.SendClipboardData(data);
    });

    Clipboard notice{};
    notice.seq = 7;
    notice.formats = {ClipboardFormat::Text};
    notice.text_bytes = static_cast<std::uint32_t>(std::string(kRemoteText).size());
    (void)client.SendClipboard(notice);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline &&
           host.channel()->state() != nycdesk::transport::ChannelState::Closed) {
      (void)client.Pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  host.Stop();
  const std::string log = capture.Read();
  std::remove(log_path.c_str());

  CHECK(started);
  CHECK(handshook);
  CHECK(got_get);
  CHECK_EQ(seen_get.seq, 7u);
  CHECK(seen_get.format == ClipboardFormat::Text);
  CHECK_EQ(backend.writes.size(), static_cast<std::size_t>(1));
  if (!backend.writes.empty()) {
    CHECK_EQ(backend.writes[0].text, std::string(kRemoteText));
  }
  CHECK(HasLine(log, "clipboard_notice seq=7 formats=[Text]"));
  CHECK(HasLine(log, "clipboard_get sent seq=7 format=Text"));
  CHECK(HasLine(log, "clipboard_apply format=Text ok=1"));
  CHECK(HasLine(log, "clipboard=enabled backend=native"));
}

// 默认开启（用户 2026-12-27）：不给任何启用参数，宿主本端剪贴板变化就推通知，
// 对端 clipboard_get 能拿到内容。反向验证：把 HostFileSession 的剪贴板接线改回
// 条件开关，这条用例立刻红（收不到 notice / data）。
TEST(host_clipboard_default_on_pushes_notice_and_serves_get) {
  FakeClipboard backend;
  backend.kinds = {nycdesk::session::ClipboardKind::Text};
  backend.text = "host-before";
  backend.seq = 1;

  HostConfig config;
  config.require_code = kPairCode;
  config.echo_only = true;
  config.clipboard_backend = &backend;
  config.host_stall_exit_ms = 0;

  const std::string log_path = TempLogPath("host_clipboard_push");
  StdoutCapture capture(log_path);
  InProcessHost host;
  const bool started = host.Start(config);
  const bool handshook = started && host.Handshake(config.require_code);

  bool got_notice = false;
  Clipboard seen_notice{};
  bool got_data = false;
  nycdesk::protocol::ClipboardData seen_data{};
  if (started && handshook) {
    PeerSessionConfig client_config;
    client_config.local_role = nycdesk::protocol::Role::Client;
    client_config.auto_active = true;
    PeerSession client(*host.channel(), host.clock(), client_config);
    client.SetClipboardHandler([&](const Clipboard& notice) {
      got_notice = true;
      seen_notice = notice;
      ClipboardGet request{};
      request.seq = notice.seq;
      request.format = ClipboardFormat::Text;
      (void)client.SendClipboardGet(request);
    });
    client.SetClipboardDataHandler([&](const nycdesk::protocol::ClipboardData& data) {
      got_data = true;
      seen_data = data;
    });

    // 第一拍只建立基线；等宿主轮询过一轮后再改本端剪贴板。
    (void)nycdesk::test::WaitForLogLine(log_path, "clipboard=enabled", 2000);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    backend.seq = 2;
    backend.text = "host-after";

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline && !got_data) {
      (void)client.Pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  host.Stop();
  const std::string log = capture.Read();
  std::remove(log_path.c_str());

  CHECK(started);
  CHECK(handshook);
  CHECK(got_notice);
  CHECK_EQ(seen_notice.seq, 2u);
  CHECK_EQ(seen_notice.formats.size(), static_cast<std::size_t>(1));
  if (!seen_notice.formats.empty()) {
    CHECK(seen_notice.formats[0] == ClipboardFormat::Text);
  }
  CHECK(got_data);
  CHECK_EQ(seen_data.seq, 2u);
  CHECK(seen_data.format == ClipboardFormat::Text);
  CHECK(seen_data.is_final);
  CHECK_EQ(seen_data.text, std::string("host-after"));
  CHECK(seen_data.error_code.empty());
  CHECK(HasLine(log, "clipboard=enabled backend=native"));
}
