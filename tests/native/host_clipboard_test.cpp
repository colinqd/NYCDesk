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
using nycdesk::protocol::ClipboardData;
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
  config.allow_clipboard = true;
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
      ClipboardData data{};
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
}
