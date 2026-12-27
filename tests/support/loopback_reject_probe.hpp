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
  int playback_start_calls{0};
  int playback_stop_calls{0};
  bool playback_running{false};
};

// 最小采集后端：一台 mic，Start 后只交一块 PCM（之后 NotFound，避免宿主 PumpAudio
// 在「每拍都有数据」的假后端上死循环）。只给真 RunHost 的拒绝路径用例用。
class ProbeCaptureBackend final : public media::AudioCaptureBackend {
 public:
  Status Enumerate(std::vector<media::AudioDeviceInfo>* out) override {
    ++enumerate_calls;
    out->clear();
    media::AudioDeviceInfo mic{};
    mic.audio_id = "mic-a";
    mic.name = "mic-a-name";
    mic.is_default = true;
    mic.endpoint = media::AudioEndpoint::Capture;
    out->push_back(mic);
    return Status::Ok;
  }
  Status Start(const media::AudioCaptureRequest& request, std::uint16_t* actual_rate,
               std::uint8_t* actual_channels, media::AudioStartOutcome* outcome) override {
    ++start_calls;
    last_request = request;
    running_ = true;
    delivered_ = false;
    *actual_rate = media::kAudioSampleRate;
    *actual_channels = media::kAudioChannels;
    *outcome = media::AudioStartOutcome::Started;
    return Status::Ok;
  }
  Status Acquire(media::PcmBlock* out) override {
    if (!running_ || delivered_) {
      return Status::NotFound;
    }
    delivered_ = true;
    out->data = buffer_.data();
    out->frames = media::kAudioBlockFrames;
    out->timestamp_us = 0;
    return Status::Ok;
  }
  bool TakeDeviceLost() override { return false; }
  Status Stop() override {
    ++stop_calls;
    running_ = false;
    return Status::Ok;
  }
  bool running() const override { return running_; }

  std::vector<std::int16_t> buffer_ =
      std::vector<std::int16_t>(media::kAudioBlockFrames * media::kAudioChannels, 100);
  media::AudioCaptureRequest last_request{};
  int enumerate_calls{0};
  int start_calls{0};
  int stop_calls{0};
  bool running_{false};
  bool delivered_{false};
};

// 最小播放后端：只回答「起播成功 / 被停了几次」，让 mic 推流中拒绝 loopback 的用例
// 能断言本机播放确实被停掉（PR-2 复核 medium 3）。
class ProbePlayback final : public media::AudioPlaybackBackend {
 public:
  media::AudioPlaybackOutcome Start(const media::AudioPlaybackConfig&, std::string* detail) override {
    ++start_calls;
    running = true;
    if (detail != nullptr) {
      detail->clear();
    }
    return media::AudioPlaybackOutcome::Started;
  }
  void Submit(std::uint64_t, const std::uint8_t*, std::size_t, std::uint16_t) override {}
  void Stop() override {
    ++stop_calls;
    running = false;
  }
  media::AudioPlaybackStats Stats() const override { return media::AudioPlaybackStats{}; }
  bool DeviceLost() const override { return false; }

  int start_calls{0};
  int stop_calls{0};
  bool running{false};
};

// 用一台只挂 Capture 端点的宿主跑一场真会话：CLI 走 --audio-loopback，或 AudioControl
// 走 source=1。宿主必须一个 audio_start 都没收到（start_calls 由调用方从后端读）。
// allow_audio=false 用来验「未授权」分流；start_mic_first=true 先起 mic 再请求 loopback，
// 验拒绝时当前流/播放确实被停掉（PR-2 复核 medium 2/3）。
inline LoopbackRejectOutcome RunLoopbackAgainstCaptureOnlyHost(
    media::AudioCaptureBackend* backend, bool use_audio_control, const char* tag,
    bool allow_audio = true, bool start_mic_first = false) {
  LoopbackRejectOutcome out;
  const std::uint16_t port = ReserveFreePort();
  if (port == 0) {
    return out;
  }
  std::atomic<bool> stop{false};
  session::HostConfig host_config;
  host_config.require_code = "448448";
  host_config.echo_only = true;
  host_config.allow_audio = allow_audio;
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

  ProbePlayback playback;
  session::ClientConfig client;
  client.endpoint = LoopbackEndpoint(port);
  client.tls.enabled = false;
  client.srp_code = "448448";
  client.receive_sec = start_mic_first ? 2 : (use_audio_control ? 1 : 2);
  client.audio_loopback = !use_audio_control;
  client.audio_playback = &playback;
  std::shared_ptr<session::AudioControl> control;
  if (use_audio_control) {
    control = std::make_shared<session::AudioControl>();
    session::AudioRequest request{};
    request.start = true;
    request.source = start_mic_first ? 0 : 1;
    control->RequestStart(request);
    client.audio_control = control;
    bool loopback_requested = false;
    client.on_audio_state = [&](const protocol::AudioState&) {
      const session::AudioControl::Snapshot snapshot = control->snapshot();
      out.control_state_seen = true;
      out.control_state = snapshot.state;
      out.control_code = snapshot.error_code;
      out.control_message = snapshot.message;
      if (start_mic_first && !loopback_requested &&
          snapshot.state == protocol::AudioStreamState::Streaming) {
        loopback_requested = true;
        session::AudioRequest loopback{};
        loopback.start = true;
        loopback.source = 1;
        control->RequestStart(loopback);
      }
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
  out.playback_start_calls = playback.start_calls;
  out.playback_stop_calls = playback.stop_calls;
  out.playback_running = playback.running;
  return out;
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_LOOPBACK_REJECT_PROBE_HPP_
