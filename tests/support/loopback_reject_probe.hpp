// 「新主控端 + 旧被控端（audio_list 全为 Capture）」的进程内会话夹具（PR-2 复核 medium 2）。
//
// 为什么抽到 support：这条判据要真跑 RunHost + RunClient（真 TCP、真 SRP、真会话循环），
// 起线程/拿端口/收工这套脚手架与用例本身无关；放在用例文件里既会撑大 include 块，也会
// 让下一条同类用例再贴一遍（dup 门禁 2026-12-01 的教训）。

#ifndef NYCDESK_TESTS_LOOPBACK_REJECT_PROBE_HPP_
#define NYCDESK_TESTS_LOOPBACK_REJECT_PROBE_HPP_

#include <chrono>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>

#include "encoder_stub.hpp"
#include "nycdesk/media/audio.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/audio_client.hpp"
#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "session_probe.hpp"
#include "stdout_capture.hpp"

namespace nycdesk {
namespace test {

struct LoopbackRejectOutcome {
  Status status{Status::Internal};
  std::string log;
  bool control_state_seen{false};
  protocol::AudioStreamState control_state{protocol::AudioStreamState::Stopped};
  std::string control_code;
  std::string control_message;
};

// 用一台只挂 Capture 端点的宿主跑一场真会话：CLI 走 --audio-loopback，或 AudioControl
// 走 source=1。宿主必须一个 audio_start 都没收到（start_calls 由调用方从后端读）。
inline LoopbackRejectOutcome RunLoopbackAgainstCaptureOnlyHost(
    media::AudioCaptureBackend* backend, bool use_audio_control, const char* tag) {
  LoopbackRejectOutcome out;
  const std::uint16_t port = ReserveFreePort();
  if (port == 0) {
    return out;
  }
  std::atomic<bool> stop{false};
  session::HostConfig host_config;
  host_config.require_code = "448448";
  host_config.echo_only = true;
  host_config.allow_audio = true;
  host_config.audio_backend = backend;
  host_config.video = false;
  host_config.print_port = false;
  host_config.host_stall_exit_ms = 0;
  host_config.port = port;
  std::snprintf(host_config.bind_addr, sizeof(host_config.bind_addr), "%s", "127.0.0.1");
  host_config.stop_requested = &stop;
  std::atomic<bool> host_done{false};
  StdoutCapture capture(TempLogPath(tag));
  std::thread host([&]() {
    (void)session::RunHost(host_config);
    host_done.store(true);
  });

  session::ClientConfig client;
  client.endpoint = LoopbackEndpoint(port);
  client.tls.enabled = false;
  client.srp_code = "448448";
  client.receive_sec = use_audio_control ? 1 : 2;
  client.audio_loopback = !use_audio_control;
  std::shared_ptr<session::AudioControl> control;
  if (use_audio_control) {
    control = std::make_shared<session::AudioControl>();
    session::AudioRequest request{};
    request.start = true;
    request.source = 1;
    control->RequestStart(request);
    client.audio_control = control;
    client.on_audio_state = [&](const protocol::AudioState&) {
      const session::AudioControl::Snapshot snapshot = control->snapshot();
      out.control_state_seen = true;
      out.control_state = snapshot.state;
      out.control_code = snapshot.error_code;
      out.control_message = snapshot.message;
    };
  }
  SetStubDecoderAvailable(true);
  out.status = session::RunClient(client);
  SetStubDecoderAvailable(false);
  for (int i = 0; i < 100 && !host_done.load(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  if (!host_done.load()) {
    stop.store(true);
  }
  host.join();
  out.log = capture.Read();
  return out;
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_LOOPBACK_REJECT_PROBE_HPP_
