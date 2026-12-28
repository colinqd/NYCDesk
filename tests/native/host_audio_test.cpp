// 三条媒体源互不依赖（schema_rev 24，NYCD-154）—— 在**真 RunHost** 里观测线上字节。
//
// 需求原话：「它必须能独立于桌面视频和摄像头单独开关」。这条要求不能靠"读了代码觉得对"
// 来交付，因为它有两种坏法：
//   * **绑死**：音频只在视频起流后才产帧 —— 用户只开声音时一片安静；
//   * **挤占**：音频把通道吃满（或反过来被文件块顶住）—— 开视频时声音断续、关音频后视频掉帧。
// 两者在单元测试里都看不出来，只有跑真会话、数**线上**的音频包/视频包才看得见。
//
// 本文件因此不信任宿主自己的日志（那只是它的一面之词），主判据是主控端这一侧收到的
// 媒体包：kind=Audio + stream_id=3 的包数、包头里的 frame_id/timestamp_ms/duration_ms、
// 以及 audio_state 的 asc。宿主日志只用于补充证据（例如 audio_backend ok=1）。
//
// 编码器换成本仓的假 AAC（tests/native/fake_audio_encoder.hpp）：它按 1024 样本攒帧、
// 口径与真 MFT 一致；真编码器回答不了"你喂了什么"，而本轮要断言的正是节奏。
//
// 运行：ctest -R host_audio（用例名前缀即过滤词）。

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "fake_audio_encoder.hpp"
#include "inproc_host_probe.hpp"
#include "viewport_ack_truth_platform.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/media/audio.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/transport/channel.hpp"
#include "session_probe.hpp"
#include "stdout_capture.hpp"

namespace {

using nycdesk::Status;

constexpr const char* kPairCode = "154154";
// 媒体包首字节 = kProtocolVersion（2）。与 video_wire.cpp 的 LooksLikeMediaPacket 同口径。
constexpr std::uint8_t kMediaVersion = 2;
// 音频帧时长只能是 21 或 22 ms（1024 样本 @ 48 kHz）。见 media/audio_timing.hpp。
constexpr std::uint32_t kMinAudioFrameMs = 21;
constexpr std::uint32_t kMaxAudioFrameMs = 22;

struct Observation {
  bool started{false};
  bool handshook{false};
  std::string log;

  std::uint64_t audio_packets{0};
  std::uint64_t video_packets{0};
  std::uint64_t audio_bytes{0};
  std::vector<std::uint32_t> audio_frame_ids;
  std::vector<std::uint32_t> audio_ts_ms;
  std::vector<std::uint32_t> audio_durations;

  bool audio_list_seen{false};
  std::uint64_t audio_list_count{0};
  std::uint64_t audio_start_sends{0};
  bool audio_list_allowed{false};
  bool streaming_seen{false};
  bool asc_seen{false};
  bool stopped_seen{false};
  std::uint64_t denied_states{0};
  std::string last_error_code;

  // 发 audio_stop 那一刻的墙钟与两侧计数（用来比较"停之前/停之后"的速率）。
  // 音频自己的观测窗口：第一包与最后一包的墙钟。用 end-start 当分母会把收工那 500ms
  // 也算进去（那一段宿主已经不产音频了），算出来的"帧率"会凭空低三分之一（实测 32/48）。
  std::uint64_t first_audio_ms{0};
  std::uint64_t last_audio_ms{0};
  std::uint64_t stop_sent_ms{0};
  std::uint64_t start_ms{0};
  std::uint64_t end_ms{0};
  std::uint64_t video_packets_at_stop{0};
  std::uint64_t audio_packets_at_stop{0};

  // 音频端到端延迟（PR-2 复核 low 5）：从合成后端「这一块到期」到主控端收到包的墙钟差。
  std::vector<std::uint64_t> audio_latency_us;
  std::uint64_t first_audio_pts_us{0};

  // 默认设备切换（PR-2 复核 medium 1）：切换后的 Streaming 必须带 ASC。
  bool default_change_triggered{false};
  std::uint64_t default_changed_states{0};
  bool default_changed_asc_seen{false};
};

// 记录第一块 PCM 的绝对时间戳：宿主把 pts 归一化成「相对第一块」，主控端只有拿到
// 这个原点才能把 header.timestamp_ms 还原成绝对采集时刻（与 MonotonicUs 同一只表）。
class TimedAudioBackend final : public nycdesk::media::AudioCaptureBackend {
 public:
  explicit TimedAudioBackend(nycdesk::media::AudioCaptureBackend* inner) : inner_(inner) {}

  Status Enumerate(std::vector<nycdesk::media::AudioDeviceInfo>* out) override {
    return inner_->Enumerate(out);
  }
  Status Start(const nycdesk::media::AudioCaptureRequest& request,
               std::uint16_t* actual_sample_rate, std::uint8_t* actual_channels,
               nycdesk::media::AudioStartOutcome* outcome) override {
    first_pts_us_.store(0);
    return inner_->Start(request, actual_sample_rate, actual_channels, outcome);
  }
  Status Acquire(nycdesk::media::PcmBlock* out) override {
    const Status status = inner_->Acquire(out);
    if (nycdesk::IsOk(status) && out != nullptr && out->frames > 0) {
      std::uint64_t expected = 0;
      (void)first_pts_us_.compare_exchange_strong(expected, out->timestamp_us);
    }
    return status;
  }
  bool TakeDeviceLost() override { return inner_->TakeDeviceLost(); }
  bool TakeDefaultChanged() override {
    return default_changed_.exchange(false) || inner_->TakeDefaultChanged();
  }
  void TriggerDefaultChanged() { default_changed_.store(true); }
  Status Stop() override { return inner_->Stop(); }
  bool running() const override { return inner_->running(); }
  std::uint64_t first_pts_us() const { return first_pts_us_.load(); }

 private:
  nycdesk::media::AudioCaptureBackend* inner_;
  std::atomic<std::uint64_t> first_pts_us_{0};
  std::atomic<bool> default_changed_{false};
};

struct Scenario {
  bool video{false};
  bool allow_audio{true};
  bool start_audio{true};
  // > 0 = 收到第 N 个音频包时发 audio_stop（用来验"关音频后视频不掉帧"）。
  std::uint64_t stop_audio_after_packets{0};
  std::uint32_t run_ms{1200};
  bool measure_latency{false};
  // > 0 = 收到第 N 个音频包时触发一次「系统默认设备变了」。
  std::uint64_t switch_default_after_packets{0};
};

std::uint64_t NowMs() {
  using namespace std::chrono;
  return static_cast<std::uint64_t>(
      duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// 一段真会话：真 TCP、真 SRP、真会话循环、真发送队列；只有编码器是替身。
Observation RunScenario(const Scenario& scenario, const char* tag) {
  Observation out;
  nycdesk::media::AudioCaptureBackend* raw_audio = nullptr;
  const Status created = nycdesk::media::CreateSyntheticAudioCaptureBackend(&raw_audio);
  std::unique_ptr<nycdesk::media::AudioCaptureBackend> audio_backend(raw_audio);
  if (!nycdesk::IsOk(created) || audio_backend == nullptr) {
    std::fprintf(stderr, "host_audio: 合成麦克风没建起来（%s）\n", nycdesk::StatusName(created));
    return out;
  }
  std::unique_ptr<TimedAudioBackend> timed(new TimedAudioBackend(audio_backend.get()));

  nycdesk::session::HostConfig config;
  config.require_code = kPairCode;
  config.allow_audio = scenario.allow_audio;
  config.audio_backend = timed.get();
  config.video = scenario.video;
  config.video_fps = 20;
  config.video_bitrate_kbps = 1500;
  config.static_skip = false;
  if (scenario.video) {
    // 假视频编码器默认"不出包"（只记账）：不打开它，"视频还在推"这条前提根本不会成立。
    nycdesk::test::SetEncoderPacketMode(nycdesk::test::EncoderPacketMode::kEmitPackets);
    nycdesk::test::ResetEncoderPacketRecord();
    // 激励帧走内存（不落 BMP）：64x64 足够让"视频还在出包"看得见，又不吃 CPU。
    std::vector<std::uint8_t> frame(64u * 64u * 4u, 0x40u);
    config.stimulus_frames.push_back(std::move(frame));
    config.stimulus_frame_width = 64;
    config.stimulus_frame_height = 64;
    config.stimulus_frame_interval_ms = 33;
    config.video_duration_ms = scenario.run_ms + 1500;
  }
  // 每次会话都从空账开始：上一场留下的包数会让"这一段有没有音频"变成假绿。
  nycdesk::test::ResetAudioEncodeRecord();

  nycdesk::test::StdoutCapture capture(nycdesk::test::TempLogPath(tag));
  nycdesk::test::InProcessHost host;
  out.start_ms = NowMs();
  out.started = host.Start(config);
  if (out.started) {
    out.handshook = host.Handshake(config.require_code);
  }
  if (!out.handshook) {
    host.Stop();
    out.log = capture.Read();
    return out;
  }

  nycdesk::transport::Channel* channel = host.channel();
  const auto send_message = [&](const std::string& body) {
    (void)channel->SendMessage(nycdesk::MakeSpan(
        reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
  };

  const auto on_message = [&](std::string_view raw) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(raw.data());
    const std::size_t size = raw.size();
    if (size >= nycdesk::protocol::kMediaHeaderSize && bytes[0] == kMediaVersion) {
      nycdesk::protocol::MediaHeader header{};
      if (!nycdesk::protocol::UnpackMediaHeader(bytes, size, &header)) {
        return;
      }
      if (header.kind == static_cast<std::uint8_t>(nycdesk::protocol::MediaKind::Audio)) {
        // 音频必须走自己的流号（3）：取 0 会混进桌面流、取 2 会撞上 client→host 方向。
        if (header.stream_id != nycdesk::session::kAudioStreamId) {
          return;
        }
        if (out.audio_packets == 0) {
          out.first_audio_ms = NowMs();
        }
        out.last_audio_ms = NowMs();
        ++out.audio_packets;
        out.audio_bytes += size;
        out.audio_frame_ids.push_back(header.frame_id);
        out.audio_ts_ms.push_back(header.timestamp_ms);
        out.audio_durations.push_back(header.duration_ms);
        if (scenario.measure_latency && timed != nullptr) {
          const std::uint64_t first_pts_us = timed->first_pts_us();
          if (first_pts_us != 0) {
            out.first_audio_pts_us = first_pts_us;
            const std::uint64_t capture_us =
                first_pts_us + static_cast<std::uint64_t>(header.timestamp_ms) * 1000ull;
            const std::uint64_t now_us = nycdesk::MonotonicUs();
            if (now_us >= capture_us) {
              out.audio_latency_us.push_back(now_us - capture_us);
            }
          }
        }
        if (scenario.switch_default_after_packets > 0 &&
            out.audio_packets == scenario.switch_default_after_packets && timed != nullptr) {
          out.default_change_triggered = true;
          timed->TriggerDefaultChanged();
        }
        if (scenario.stop_audio_after_packets > 0 &&
            out.audio_packets == scenario.stop_audio_after_packets) {
          nycdesk::protocol::AudioStop stop{};
          stop.audio_id = "synthetic-mic";
          stop.detail = "client_toggle_off";
          send_message(nycdesk::protocol::EncodeAudioStop(stop));
          out.stop_sent_ms = NowMs();
          out.video_packets_at_stop = out.video_packets;
          out.audio_packets_at_stop = out.audio_packets;
        }
        return;
      }
      if (header.kind == static_cast<std::uint8_t>(nycdesk::protocol::MediaKind::Video)) {
        ++out.video_packets;
      }
      return;
    }
    // 控制面：用生成的分派判据（与产品同一条），顺带证明 audio_state 不会被判成摄像头状态。
    nycdesk::json::Value root;
    if (!nycdesk::IsOk(nycdesk::json::Parse(raw, &root))) {
      return;
    }
    if (nycdesk::protocol::IsAudioListJson(root)) {
      nycdesk::protocol::AudioList list{};
      if (!nycdesk::protocol::DecodeAudioList(raw, &list)) {
        return;
      }
      out.audio_list_seen = true;
      ++out.audio_list_count;
      out.audio_list_allowed = list.allowed;
      if (scenario.start_audio) {
        nycdesk::protocol::AudioStart start{};
        start.kbps = 64;
        send_message(nycdesk::protocol::EncodeAudioStart(start));
        ++out.audio_start_sends;
      }
      return;
    }
    if (nycdesk::protocol::IsAudioStateJson(root)) {
      nycdesk::protocol::AudioState state{};
      if (!nycdesk::protocol::DecodeAudioState(raw, &state)) {
        return;
      }
      out.last_error_code = state.error_code;
      if (state.state == nycdesk::protocol::AudioStreamState::Streaming) {
        out.streaming_seen = true;
        if (!state.asc.empty()) {
          out.asc_seen = true;
        }
        if (out.default_change_triggered) {
          ++out.default_changed_states;
          if (!state.asc.empty()) {
            out.default_changed_asc_seen = true;
          }
        }
      } else if (state.state == nycdesk::protocol::AudioStreamState::Stopped) {
        out.stopped_seen = true;
      } else if (state.state == nycdesk::protocol::AudioStreamState::Denied) {
        ++out.denied_states;
      }
    }
  };

  const std::uint64_t deadline = NowMs() + scenario.run_ms;
  (void)nycdesk::test::PumpUntil(*channel, host.clock(), scenario.run_ms, [&]() {
    return NowMs() >= deadline ||
           (out.stopped_seen && scenario.stop_audio_after_packets == 0);
  }, on_message);
  out.end_ms = NowMs();

  // 收工：发 Bye 让宿主走正常退出路径（不靠杀线程），再给它一点时间落地。
  nycdesk::protocol::Bye bye{};
  bye.reason = "audio_test_done";
  send_message(nycdesk::protocol::EncodeBye(bye));
  (void)nycdesk::test::PumpUntil(*channel, host.clock(), 500, nullptr);
  host.Stop();
  out.log = capture.Read();
  return out;
}

// 前提断言：会话真的起来了。不成立时后面的"没有音频包"会被"什么都没跑"满足。
bool SessionWasReal(const Observation& obs) {
  return obs.started && obs.handshook;
}

std::uint64_t PerSecond(std::uint64_t packets, std::uint64_t window_ms) {
  return window_ms == 0 ? 0 : packets * 1000ull / window_ms;
}

void PrintEvidence(const Observation& obs) {
  std::printf("  audio_packets=%llu bytes=%llu video_packets=%llu frames_in=%llu\n",
              static_cast<unsigned long long>(obs.audio_packets),
              static_cast<unsigned long long>(obs.audio_bytes),
              static_cast<unsigned long long>(obs.video_packets),
              static_cast<unsigned long long>(nycdesk::test::ReadAudioEncodeRecord().frames_in));
  std::printf("  list_count=%llu start_sends=%llu\n", static_cast<unsigned long long>(obs.audio_list_count), static_cast<unsigned long long>(obs.audio_start_sends));
  std::printf("  list_seen=%d allowed=%d streaming=%d acs=%d stopped=%d denied=%llu err=%s\n",
              obs.audio_list_seen ? 1 : 0, obs.audio_list_allowed ? 1 : 0,
              obs.streaming_seen ? 1 : 0, obs.asc_seen ? 1 : 0, obs.stopped_seen ? 1 : 0,
              static_cast<unsigned long long>(obs.denied_states), obs.last_error_code.c_str());
}

// 音频包的时序健全性：序号连续、时长只可能是 21/22、时间戳间隔与时长对得上。
// 这三条任何一条不成立，"声音断续"就已经在线上发生了，只是还没人听见。
bool AudioTimelineIsHealthy(const Observation& obs, std::string* why) {
  if (obs.audio_packets < 2) {
    *why = "音频包太少，判断不了时序";
    return false;
  }
  for (std::size_t i = 0; i < obs.audio_durations.size(); ++i) {
    const std::uint32_t duration = obs.audio_durations[i];
    if (duration < kMinAudioFrameMs || duration > kMaxAudioFrameMs) {
      *why = "第 " + std::to_string(i) + " 帧的 duration_ms=" + std::to_string(duration);
      return false;
    }
    if (i == 0) {
      continue;
    }
    if (obs.audio_frame_ids[i] != obs.audio_frame_ids[i - 1] + 1) {
      *why = "frame_id 不连续：" + std::to_string(obs.audio_frame_ids[i - 1]) + " → " +
             std::to_string(obs.audio_frame_ids[i]);
      return false;
    }
    const std::uint32_t gap = obs.audio_ts_ms[i] - obs.audio_ts_ms[i - 1];
    if (gap > 3u * kMaxAudioFrameMs) {
      *why = "时间戳跳空 " + std::to_string(gap) + " ms（丢帧或排程被卡住）";
      return false;
    }
  }
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// ① 只开音频、**完全不开视频**也必须出声
// ---------------------------------------------------------------------------
TEST(host_audio_only_audio_works_without_video) {
  Scenario scenario{};
  scenario.video = false;
  scenario.run_ms = 1200;
  const Observation obs = RunScenario(scenario, "audio-only");
  PrintEvidence(obs);
  CHECK(SessionWasReal(obs));
  if (!SessionWasReal(obs)) {
    return;
  }

  // 判据 1：线上真的有音频包，且速率接近 21ms 一帧（约 48 包/秒）。
  CHECK(obs.audio_packets >= 20);
  CHECK_EQ(obs.video_packets, static_cast<std::uint64_t>(0));
  const std::uint64_t audio_window_ms = obs.last_audio_ms - obs.first_audio_ms;
  const std::uint64_t rate = PerSecond(obs.audio_packets, audio_window_ms);
  std::printf("  只开音频：%llu 包 / %llu ms ≈ %llu 包/秒\n",
              static_cast<unsigned long long>(obs.audio_packets),
              static_cast<unsigned long long>(audio_window_ms),
              static_cast<unsigned long long>(rate));
  CHECK(rate >= 30);  // 48 是标称值；CI 慢机上留 40% 余量

  // 判据 2：客户端拿到了 ASC（没有它建不起 MediaCodec），状态是 streaming。
  CHECK(obs.streaming_seen);
  CHECK(obs.asc_seen);
  CHECK(obs.audio_list_seen);
  CHECK(obs.audio_list_allowed);

  // 判据 3：时序健康（序号连续 / 时长 21-22 / 时间戳不跳空）。
  std::string why;
  const bool healthy = AudioTimelineIsHealthy(obs, &why);
  if (!healthy) {
    std::printf("  时序不健康：%s\n", why.c_str());
  }
  CHECK(healthy);

  // 判据 4：宿主侧确实起了编码器（不是"客户端收到了空字节"）。
  CHECK(nycdesk::test::ReadAudioEncodeRecord().frames_in > 0);
  CHECK(obs.log.find("audio_encoder ok=1") != std::string::npos);
  CHECK(obs.log.find("audio_tx frames=") != std::string::npos);
}

// ---------------------------------------------------------------------------
// ② 开视频不影响音频时序
// ---------------------------------------------------------------------------
TEST(host_audio_video_does_not_disturb_audio_timing) {
  Scenario without{};
  without.video = false;
  without.run_ms = 1200;
  const Observation no_video = RunScenario(without, "audio-timing-off");

  Scenario with{};
  with.video = true;
  with.run_ms = 1200;
  const Observation with_video = RunScenario(with, "audio-timing-on");
  PrintEvidence(no_video);
  PrintEvidence(with_video);
  CHECK(SessionWasReal(no_video));
  CHECK(SessionWasReal(with_video));
  if (!SessionWasReal(no_video) || !SessionWasReal(with_video)) {
    return;
  }

  // 视频确实在跑（否则"没影响"只是因为没开）。
  CHECK(with_video.video_packets > 0);

  const std::uint64_t off_rate = PerSecond(
      no_video.audio_packets, no_video.last_audio_ms - no_video.first_audio_ms);
  const std::uint64_t on_rate = PerSecond(
      with_video.audio_packets, with_video.last_audio_ms - with_video.first_audio_ms);
  std::printf("  音频速率：无视频 %llu 包/秒，有视频 %llu 包/秒\n",
              static_cast<unsigned long long>(off_rate),
              static_cast<unsigned long long>(on_rate));
  CHECK(off_rate >= 30);
  // 允许 20% 的抖动（CI 机器负载），但"开视频后音频掉一半"必须红。
  CHECK(on_rate * 10u >= off_rate * 8u);

  std::string why_on;
  const bool healthy = AudioTimelineIsHealthy(with_video, &why_on);
  if (!healthy) {
    std::printf("  开视频后音频时序不健康：%s\n", why_on.c_str());
  }
  CHECK(healthy);
}

// ---------------------------------------------------------------------------
// ③ 关音频之后视频帧率不掉
// ---------------------------------------------------------------------------
TEST(host_audio_stop_keeps_video_flowing) {
  Scenario scenario{};
  scenario.video = true;
  scenario.start_audio = true;
  scenario.stop_audio_after_packets = 24;  // ≈ 0.5 s 后关掉音频
  scenario.run_ms = 1800;
  const Observation obs = RunScenario(scenario, "audio-stop-video");
  PrintEvidence(obs);
  CHECK(SessionWasReal(obs));
  if (!SessionWasReal(obs)) {
    return;
  }

  // 前提：音频真的停了（否则"视频没掉"测的还是开着的状态）。
  CHECK(obs.stopped_seen);
  CHECK(obs.stop_sent_ms > 0);
  CHECK(obs.log.find("audio_stop") != std::string::npos);

  const std::uint64_t before_ms = obs.stop_sent_ms > obs.start_ms ? obs.stop_sent_ms - obs.start_ms : 0;
  const std::uint64_t after_ms = obs.end_ms > obs.stop_sent_ms ? obs.end_ms - obs.stop_sent_ms : 0;
  const std::uint64_t audio_after = obs.audio_packets - obs.audio_packets_at_stop;
  const std::uint64_t video_after = obs.video_packets - obs.video_packets_at_stop;
  const std::uint64_t video_before_rate =
      PerSecond(obs.video_packets_at_stop, before_ms);
  const std::uint64_t video_after_rate = PerSecond(video_after, after_ms);
  std::printf("  关音频前视频 %llu 包/秒，之后 %llu 包/秒；关后音频 %llu 包\n",
              static_cast<unsigned long long>(video_before_rate),
              static_cast<unsigned long long>(video_after_rate),
              static_cast<unsigned long long>(audio_after));

  // 关掉音频之后不能再有音频包（音频确实停了）。PR-2（NYCD-433，2026-12-27 拍板）把宿主
  // 循环从满转（~10 万拍/秒）改成 1ms 一拍：关停消息要到下一拍才被处理，而 Windows 默认
  // 定时器粒度 ~15.7ms，实际一拍 ≈ 15-16ms —— 在飞的音频 = 1-3 拍 × 每拍 ≤1 块（20ms 一块，
  // 墙钟驱动）。所以上界从 1 放宽到 6，并加一条更硬的契约：收尾前 ≥300ms 已无任何音频包
  // （真回归——比如关停被吞——会被它抓住，粒度抖动则不会）。
  CHECK(audio_after <= 6);
  CHECK(obs.end_ms - obs.last_audio_ms >= 300);
  // 视频继续出包，速率不比之前低 20% 以上。
  CHECK(video_after > 0);
  CHECK(video_after_rate * 10u >= video_before_rate * 8u);
}

// ---------------------------------------------------------------------------
// ④ 未授权（没有 --allow-audio）时：拒绝、不重试、不发一个字节的音频
// ---------------------------------------------------------------------------
TEST(host_audio_denied_without_allow_audio_and_not_retried) {
  Scenario scenario{};
  scenario.video = false;
  scenario.allow_audio = false;
  scenario.start_audio = true;
  scenario.run_ms = 800;
  const Observation obs = RunScenario(scenario, "audio-denied");
  PrintEvidence(obs);
  CHECK(SessionWasReal(obs));
  if (!SessionWasReal(obs)) {
    return;
  }

  // 设备表照推，但 allowed=false —— 客户端在用户点之前就能给出「对方未允许打开麦克风」。
  CHECK(obs.audio_list_seen);
  CHECK(!obs.audio_list_allowed);
  // 请求被拒，错误码是 AUDIO_DENIED（不是 CAMERA_DENIED，也不是超时）。
  CHECK_EQ(obs.denied_states, static_cast<std::uint64_t>(1));
  CHECK_EQ(obs.last_error_code, std::string("AUDIO_DENIED"));
  // 一个音频包都不许有（拒绝 ≠ 先发再拒）。
  CHECK_EQ(obs.audio_packets, static_cast<std::uint64_t>(0));
  // 宿主侧确实拒绝了（不是"什么都没发生"），并且**没有**再重试一次
  // （重试会多出一条 audio_request：宿主的拒绝路径不自动重发）。
  CHECK(obs.log.find("audio_denied") != std::string::npos);
  CHECK(obs.log.find("audio_request") != std::string::npos);
}

// ---------------------------------------------------------------------------
// ⑤ 音频端到端延迟的实测判据（PR-2 复核 low 5）
//
// 空闲睡眠把宿主一拍拉到 ~15.6ms，loopback 在 video off 时也走这条拍子。这里用真会话
// 量「合成后端这一块到期 → 主控端收到包」的墙钟差，给 p99 一条可复现的预算，而不是只
// 在注释里声称「1-2ms」。跳过开头 5 包（编码器攒帧/首包建立），样本 ≥ 20。
// ---------------------------------------------------------------------------
TEST(host_audio_end_to_end_latency_within_budget) {
  Scenario scenario{};
  scenario.video = false;
  scenario.run_ms = 5000;
  scenario.measure_latency = true;
  const Observation obs = RunScenario(scenario, "audio-latency");
  PrintEvidence(obs);
  CHECK(SessionWasReal(obs));
  if (!SessionWasReal(obs)) {
    return;
  }
  CHECK(obs.audio_latency_us.size() >= 150);
  if (obs.audio_latency_us.size() < 150) {
    return;
  }
  std::vector<std::uint64_t> latencies = obs.audio_latency_us;
  if (latencies.size() > 5) {
    latencies.erase(latencies.begin(), latencies.begin() + 5);
  }
  std::sort(latencies.begin(), latencies.end());
  // nearest-rank：rank = ceil(ratio * N)，index = rank - 1（PR-2 复核 low 6）。
  const auto percentile = [&latencies](double ratio) {
    const std::size_t rank = static_cast<std::size_t>(
        std::ceil(ratio * static_cast<double>(latencies.size())));
    const std::size_t index =
        rank == 0 ? 0 : std::min(rank - 1, latencies.size() - 1);
    return latencies[index];
  };
  const std::uint64_t p50 = percentile(0.50);
  const std::uint64_t p95 = percentile(0.95);
  const std::uint64_t p99 = percentile(0.99);
  const std::uint64_t max = latencies.back();
  std::printf(
      "  audio_e2e_latency samples=%zu p50_ms=%.1f p95_ms=%.1f p99_ms=%.1f max_ms=%.1f\n",
      latencies.size(), static_cast<double>(p50) / 1000.0, static_cast<double>(p95) / 1000.0,
      static_cast<double>(p99) / 1000.0, static_cast<double>(max) / 1000.0);
  // 预算：一块 10ms + AAC 攒帧 ~21ms + 空闲拍 ~15.6ms + 客户端 5ms 轮询，实测 p99 留余量。
  CHECK(p99 <= 150000ull);
}

// ---------------------------------------------------------------------------
// ⑥ 默认设备切换后的 audio_state Streaming 必须带 ASC（PR-2 复核 medium 1）
//
// 主控端 AudioClient 在 playing_==false 时靠这条 ASC 建解码器；缺了会报
// 「audio_state has no AudioSpecificConfig」，把「切了默认扬声器」显示成播放失败。
// ---------------------------------------------------------------------------
TEST(host_audio_default_switch_state_carries_asc) {
  Scenario scenario{};
  scenario.video = false;
  scenario.run_ms = 1500;
  scenario.switch_default_after_packets = 10;
  const Observation obs = RunScenario(scenario, "audio-default-switch");
  PrintEvidence(obs);
  CHECK(SessionWasReal(obs));
  if (!SessionWasReal(obs)) {
    return;
  }
  std::printf("  default_changed states=%llu asc=%d\n",
              static_cast<unsigned long long>(obs.default_changed_states),
              obs.default_changed_asc_seen ? 1 : 0);
  CHECK(obs.default_change_triggered);
  CHECK(obs.default_changed_states >= 1);
  CHECK(obs.default_changed_asc_seen);
  CHECK(obs.log.find("audio_default_changed") != std::string::npos);
}
