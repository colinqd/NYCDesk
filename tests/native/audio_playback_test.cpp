// 主控端播放侧的两块纯逻辑（schema_rev 29，COL-255）：抖动缓冲 + 状态机。
//
// 抖动缓冲判据与 Android 的 AudioJitterBufferTest 同口径（目标 80 / 下限 60 / 上限 120）：
//   1. 攒够目标水位才开始播，之前交整块静音；
//   2. 序号跳空时，水位不足 → 补静音；水位够 → 跳过缺口；
//   3. 超上限丢**最旧**的帧（延迟不许永久累积）；
//   4. 迟到/重复帧直接丢；
//   5. **绝不提前播下一帧**：欠载时交静音，剩下的样本留到下一块。
// 状态机守的是另一件事：把「设备打不开」翻成哪条错误码 —— AUDIO_NO_DEVICE 与 AUDIO_BUSY
// 混用会让用户去插耳机而真正该做的是关掉占用的程序。

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/errors_gen.hpp"
#include "nycdesk/media/audio_jitter.hpp"
#include "nycdesk/media/audio_player.hpp"
#include "nycdesk/session/audio_client.hpp"

namespace {

using nycdesk::media::AudioJitterBuffer;
using nycdesk::media::AudioJitterStats;
using nycdesk::media::AudioPlaybackBackend;
using nycdesk::media::AudioPlaybackConfig;
using nycdesk::media::AudioPlaybackOutcome;
using nycdesk::media::AudioPlaybackStats;
using nycdesk::protocol::AudioState;
using nycdesk::protocol::AudioStreamState;
using nycdesk::session::AudioClient;
using nycdesk::session::HostAudioControl;

// 一帧 480 样本 = 10 ms（比真实 AAC 的 1024 样本短，只为让用例的数字好读；
// 判据只依赖 duration_ms 与样本数，与帧长无关）。
constexpr std::size_t kFrameSamples = 480;

std::vector<std::int16_t> MakeFrame(std::int16_t fill) {
  return std::vector<std::int16_t>(kFrameSamples, fill);
}

std::uint64_t PushFrames(AudioJitterBuffer* jitter, std::uint64_t from_seq, int count,
                         std::int16_t fill) {
  const std::vector<std::int16_t> frame = MakeFrame(fill);
  std::uint64_t seq = from_seq;
  for (int index = 0; index < count; ++index) {
    jitter->Push(seq, frame.data(), frame.size(), 10);
    ++seq;
  }
  return seq;
}

std::vector<std::int16_t> PullBlock(AudioJitterBuffer* jitter, std::size_t frames) {
  std::vector<std::int16_t> out(frames, 0x7fff);
  jitter->Pull(out.data(), out.size());
  return out;
}

bool AllEqual(const std::vector<std::int16_t>& samples, std::int16_t value) {
  for (const std::int16_t sample : samples) {
    if (sample != value) {
      return false;
    }
  }
  return true;
}

AudioState MakeState(AudioStreamState state, bool with_asc) {
  AudioState message{};
  message.state = state;
  message.audio_id = "dev-1";
  message.sample_rate = 48000;
  message.channels = 1;
  message.frame_ms = 21;
  if (with_asc) {
    message.asc = {0x11, 0x88};  // AAC-LC / 48 kHz / 单声道
  }
  return message;
}

// 可控的假播放后端：起播结论、收到的帧与 Stop 次数都可断言。
class FakePlayback final : public AudioPlaybackBackend {
 public:
  AudioPlaybackOutcome Start(const AudioPlaybackConfig& config, std::string* detail) override {
    ++start_calls;
    last_config = config;
    if (detail != nullptr) {
      *detail = start_detail;
    }
    if (outcome == AudioPlaybackOutcome::Started) {
      running = true;
    }
    return outcome;
  }

  void Submit(std::uint64_t seq, const std::uint8_t* data, std::size_t size,
              std::uint16_t duration_ms) override {
    ++submit_calls;
    last_seq = seq;
    last_size = size;
    last_duration_ms = duration_ms;
    (void)data;
  }

  void Stop() override {
    ++stop_calls;
    running = false;
  }

  AudioPlaybackStats Stats() const override {
    AudioPlaybackStats stats{};
    stats.decoded_frames = submit_calls;
    return stats;
  }

  bool DeviceLost() const override { return device_lost; }

  AudioPlaybackOutcome outcome{AudioPlaybackOutcome::Started};
  std::string start_detail;
  /** 模拟"播到一半设备被拔掉"：渲染线程只会停，会话层靠 Poll 才发现。 */
  bool device_lost{false};
  AudioPlaybackConfig last_config;
  bool running{false};
  int start_calls{0};
  int stop_calls{0};
  int submit_calls{0};
  std::uint64_t last_seq{0};
  std::size_t last_size{0};
  std::uint16_t last_duration_ms{0};
};

const std::uint8_t kAacFrame[] = {0x01, 0x02, 0x03, 0x04};

}  // namespace

TEST(audio_jitter_waits_for_target_before_playing) {
  AudioJitterBuffer jitter(48000, 80, 60, 120);
  // 50 ms 数据：不够目标水位。
  PushFrames(&jitter, 0, 5, 0x1111);
  const std::vector<std::int16_t> block = PullBlock(&jitter, 480 * 10);
  CHECK(AllEqual(block, 0));  // 整块静音，不提前播
  CHECK(!jitter.playing());
  CHECK(jitter.stats().silence_samples >= 4800);

  // 再攒 4 帧（共 90 ms）：可以开始播，且第一块吐出的是真实帧。
  PushFrames(&jitter, 5, 4, 0x1111);
  const std::vector<std::int16_t> played = PullBlock(&jitter, 480);
  CHECK(jitter.playing());
  CHECK(AllEqual(played, 0x1111));
}

TEST(audio_jitter_gap_below_min_fills_silence) {
  AudioJitterBuffer jitter(48000, 80, 60, 120);
  PushFrames(&jitter, 0, 8, 0x2222);  // 80 ms，刚好到目标水位
  CHECK(AllEqual(PullBlock(&jitter, 480), 0x2222));
  // 先抽掉 6 帧（只剩 20 ms，< 60 ms 下限），再送一个跳空 2 帧的包（seq 8/9 丢了）。
  for (int index = 0; index < 5; ++index) {
    (void)PullBlock(&jitter, 480);
  }
  const std::vector<std::int16_t> late = MakeFrame(0x3333);
  CHECK(jitter.Push(10, late.data(), late.size(), 10));
  const AudioJitterStats stats = jitter.stats();
  CHECK_EQ(stats.gap_silence_frames, std::uint64_t{2});
  CHECK_EQ(stats.gaps_skipped, std::uint64_t{0});
  // 顺序判据：先交出还在队里的 2 帧老数据，**然后**才是补的静音，最后才是 0x3333。
  // 把静音插到队首（或把 0x3333 提前）都会让声音跳号，这一条正是钉它的。
  CHECK(AllEqual(PullBlock(&jitter, 480), 0x2222));
  CHECK(AllEqual(PullBlock(&jitter, 480), 0x2222));
  CHECK(AllEqual(PullBlock(&jitter, 480), 0));
  CHECK(AllEqual(PullBlock(&jitter, 480), 0));
  CHECK(AllEqual(PullBlock(&jitter, 480), 0x3333));
}

TEST(audio_jitter_gap_above_min_skips_without_inserting_delay) {
  AudioJitterBuffer jitter(48000, 80, 60, 120);
  PushFrames(&jitter, 0, 10, 0x4444);  // 100 ms
  const std::vector<std::int16_t> late = MakeFrame(0x5555);
  CHECK(jitter.Push(12, late.data(), late.size(), 10));  // 跳空 2 帧，水位仍 >= 60 ms
  const AudioJitterStats stats = jitter.stats();
  CHECK_EQ(stats.gap_silence_frames, std::uint64_t{0});
  CHECK_EQ(stats.gaps_skipped, std::uint64_t{2});
}

TEST(audio_jitter_gap_fills_only_to_min_watermark) {
  AudioJitterBuffer jitter(48000, 80, 60, 120);
  PushFrames(&jitter, 0, 1, 0x2468);  // 10 ms，水位远低于下限 60 ms
  const std::vector<std::int16_t> frame = MakeFrame(0x1357);
  // 跳空 10 帧（100 ms，未超上限 120 ms）：只补到下限 60 ms（5 帧），其余 5 帧跳过。
  CHECK(jitter.Push(11, frame.data(), frame.size(), 10));
  const AudioJitterStats stats = jitter.stats();
  CHECK_EQ(stats.gap_silence_frames, std::uint64_t{5});
  CHECK_EQ(stats.gaps_skipped, std::uint64_t{5});
  CHECK_EQ(stats.jitter_ms, std::uint32_t{70});  // 10 + 5×10 + 10
}

TEST(audio_jitter_gap_beyond_max_reanchors_without_silence) {
  AudioJitterBuffer jitter(48000, 80, 60, 120);
  PushFrames(&jitter, 0, 1, 0x1111);  // 10 ms
  const std::vector<std::int16_t> frame = MakeFrame(0x2222);
  // 跳空 20 帧 = 200 ms > 上限 120 ms：补静音只会被立刻丢掉，直接重锚。
  CHECK(jitter.Push(21, frame.data(), frame.size(), 10));
  const AudioJitterStats stats = jitter.stats();
  CHECK_EQ(stats.gap_silence_frames, std::uint64_t{0});
  CHECK_EQ(stats.gaps_skipped, std::uint64_t{20});
  CHECK_EQ(stats.jitter_ms, std::uint32_t{20});
}

TEST(audio_jitter_huge_gap_reanchors_without_allocating) {
  AudioJitterBuffer jitter(48000, 80, 60, 120);
  PushFrames(&jitter, 0, 1, 0x1234);  // 10 ms，水位 < 60 ms
  const std::vector<std::int16_t> frame = MakeFrame(0x5678);
  // 对端一帧把 frame_id 跳到 4e9：旧实现会逐帧补静音 4e9 次（持锁 OOM/卡死）。
  CHECK(jitter.Push(4000000000ull, frame.data(), frame.size(), 10));
  const AudioJitterStats stats = jitter.stats();
  CHECK_EQ(stats.gap_silence_frames, std::uint64_t{0});
  CHECK_EQ(stats.gaps_skipped, std::uint64_t{3999999999ull});
  CHECK(stats.jitter_ms <= 20);  // 只有两帧真实数据，没有补进任何静音
  // 重锚之后下一帧必须接得上（expected_ = 4e9 + 1），不能再被当成迟到/重复。
  CHECK(jitter.Push(4000000001ull, frame.data(), frame.size(), 10));
  CHECK_EQ(jitter.stats().late_dropped, std::uint64_t{0});
  CHECK_EQ(jitter.stats().gap_silence_frames, std::uint64_t{0});
}

TEST(audio_jitter_late_and_duplicate_frames_are_dropped) {
  AudioJitterBuffer jitter(48000, 80, 60, 120);
  PushFrames(&jitter, 0, 8, 0x6666);
  const std::vector<std::int16_t> stale = MakeFrame(0x7777);
  CHECK(!jitter.Push(3, stale.data(), stale.size(), 10));  // 迟到
  CHECK(!jitter.Push(7, stale.data(), stale.size(), 10));  // 重复
  CHECK_EQ(jitter.stats().late_dropped, std::uint64_t{2});
}

TEST(audio_jitter_overflow_drops_oldest_not_newest) {
  AudioJitterBuffer jitter(48000, 80, 60, 120);
  // 灌 30 帧（300 ms）：超上限 120 ms，只留最新的那些。
  PushFrames(&jitter, 0, 30, 0x2888);
  const AudioJitterStats stats = jitter.stats();
  CHECK(stats.overflow_dropped > 0);
  CHECK(stats.jitter_ms <= 120 + 10);  // 一帧的粒度内
  // 保留下来的必须是**最新**的帧：拉第一块时真实样本仍在（0x2888），水位不超过上限。
  CHECK(AllEqual(PullBlock(&jitter, 480), 0x2888));
}

TEST(audio_jitter_never_plays_ahead_on_underflow) {
  AudioJitterBuffer jitter(48000, 80, 60, 120);
  PushFrames(&jitter, 0, 8, 0x3999);
  CHECK(AllEqual(PullBlock(&jitter, 480), 0x3999));
  // 缓冲里只剩 70 ms；一次要 100 ms → 后 30 ms 必须是静音，不是把下一帧提前。
  const std::size_t before = jitter.stats().silence_samples;
  const std::vector<std::int16_t> block = PullBlock(&jitter, 480 * 10);
  std::size_t nonzero = 0;
  for (const std::int16_t sample : block) {
    if (sample != 0) {
      ++nonzero;
    }
  }
  CHECK_EQ(nonzero, static_cast<std::size_t>(480 * 7));
  CHECK(jitter.stats().silence_samples > before);
}

// 立体声（2026-12-15 起被控端发 2 声道）：水位按帧数算毫秒，不是按 int16 样本数。
// 按样本数算会把 50 ms 当成 100 ms —— 目标水位 80 ms 还没攒够就提前开播。
TEST(audio_jitter_stereo_watermark_counts_frames_not_samples) {
  AudioJitterBuffer jitter(48000, 80, 60, 120, 2);
  std::vector<std::int16_t> frame(kFrameSamples * 2, 0x3333);
  for (std::uint64_t seq = 0; seq < 5; ++seq) {
    CHECK(jitter.Push(seq, frame.data(), frame.size(), 10));
  }
  CHECK_EQ(jitter.stats().jitter_ms, std::uint32_t{50});
  // 50 ms < 目标 80 ms：整块静音，不提前播。
  CHECK(AllEqual(PullBlock(&jitter, kFrameSamples * 2 * 10), 0));
  CHECK(!jitter.playing());
  // 再攒 4 帧（共 90 ms）：可以开播，第一块吐出的就是真实样本。
  for (std::uint64_t seq = 5; seq < 9; ++seq) {
    CHECK(jitter.Push(seq, frame.data(), frame.size(), 10));
  }
  const std::vector<std::int16_t> played = PullBlock(&jitter, kFrameSamples * 2);
  CHECK(jitter.playing());
  CHECK(AllEqual(played, 0x3333));
}

// 换格式（单声道 → 立体声）：旧样本不能按新口径继续算，水位与序号都归零。
TEST(audio_jitter_configure_switches_channels_and_resets) {
  AudioJitterBuffer jitter(48000, 80, 60, 120);
  PushFrames(&jitter, 0, 8, 0x1111);
  CHECK(AllEqual(PullBlock(&jitter, 480), 0x1111));
  CHECK(jitter.playing());
  jitter.Configure(48000, 2);
  CHECK(!jitter.playing());
  CHECK_EQ(jitter.stats().jitter_ms, std::uint32_t{0});
  std::vector<std::int16_t> frame(kFrameSamples * 2, 0x2222);
  for (std::uint64_t seq = 0; seq < 8; ++seq) {
    CHECK(jitter.Push(seq, frame.data(), frame.size(), 10));
  }
  CHECK_EQ(jitter.stats().jitter_ms, std::uint32_t{80});
  CHECK(AllEqual(PullBlock(&jitter, kFrameSamples * 2), 0x2222));
  CHECK(jitter.playing());
}

TEST(audio_client_streaming_starts_backend_with_peer_config) {
  FakePlayback backend;
  AudioClient client(&backend);
  client.OnState(MakeState(AudioStreamState::Starting, false));
  CHECK_EQ(backend.start_calls, 0);  // 只是"请求已受理"，还不能播
  client.OnState(MakeState(AudioStreamState::Streaming, true));
  CHECK_EQ(backend.start_calls, 1);
  CHECK(client.playing());
  CHECK_EQ(backend.last_config.asc.size(), static_cast<std::size_t>(2));
  CHECK_EQ(backend.last_config.sample_rate, std::uint32_t{48000});

  // 帧只在播放中才转发。
  client.OnFrame(7, kAacFrame, sizeof(kAacFrame), 21);
  CHECK_EQ(backend.submit_calls, 1);
  CHECK_EQ(backend.last_seq, std::uint64_t{7});
}

TEST(audio_client_denied_stops_backend) {
  FakePlayback backend;
  AudioClient client(&backend);
  client.OnState(MakeState(AudioStreamState::Streaming, true));
  CHECK_EQ(backend.start_calls, 1);
  client.OnState(MakeState(AudioStreamState::Denied, false));
  CHECK_EQ(backend.stop_calls, 1);
  CHECK(!client.playing());
  client.OnFrame(8, kAacFrame, sizeof(kAacFrame), 21);
  CHECK_EQ(backend.submit_calls, 0);  // 停了就不再收
}

TEST(audio_client_no_device_maps_to_audio_no_device) {
  FakePlayback backend;
  backend.outcome = AudioPlaybackOutcome::NoDevice;
  backend.start_detail = "no default playback device";
  AudioClient client(&backend);
  client.OnState(MakeState(AudioStreamState::Streaming, true));
  CHECK(!client.playing());
  CHECK_EQ(client.last_error_code(), std::string("AUDIO_NO_DEVICE"));
  CHECK_EQ(client.last_error_message(), std::string("no default playback device"));
}

TEST(audio_client_busy_maps_to_audio_busy) {
  FakePlayback backend;
  backend.outcome = AudioPlaybackOutcome::Busy;
  AudioClient client(&backend);
  client.OnState(MakeState(AudioStreamState::Streaming, true));
  CHECK(!client.playing());
  // 与 no_device 分开：一个该关掉占用者，一个该插设备。
  CHECK_EQ(client.last_error_code(), std::string("AUDIO_BUSY"));
}

TEST(audio_client_missing_asc_is_reported_not_silent) {
  FakePlayback backend;
  AudioClient client(&backend);
  client.OnState(MakeState(AudioStreamState::Streaming, false));
  CHECK_EQ(backend.start_calls, 0);
  CHECK_EQ(client.last_error_code(), std::string("INTERNAL"));
  CHECK(!client.last_error_message().empty());
}

// 本端播放错误只属于"上一次起播"：对端回了 Stopped 之后必须清掉，否则 audio_stop 后
// client_runner 的 `if (!last_error_code().empty())` 会把 Stopped 永远盖成 Error。
TEST(audio_client_stopped_clears_previous_playback_error) {
  FakePlayback backend;
  backend.outcome = AudioPlaybackOutcome::Failed;
  backend.start_detail = "unsupported audio format";
  AudioClient client(&backend);
  client.OnState(MakeState(AudioStreamState::Streaming, true));
  CHECK_EQ(client.last_error_code(), std::string("INTERNAL"));
  client.OnState(MakeState(AudioStreamState::Stopped, false));
  CHECK(client.last_error_code().empty());
  CHECK(!client.playing());
}

TEST(audio_client_without_backend_is_capability_unsupported) {
  AudioClient client(nullptr);
  client.OnState(MakeState(AudioStreamState::Streaming, true));
  // Linux 桌面壳就是这条路：如实说本端不支持，而不是静默无声。
  CHECK_EQ(client.last_error_code(), std::string("CAPABILITY_UNSUPPORTED"));
}

TEST(audio_client_host_mute_is_not_optimistic) {
  HostAudioControl control;
  CHECK(!control.snapshot().have_state);
  control.RequestMute(true);
  nycdesk::protocol::HostAudio request{};
  CHECK(control.TakePending(&request));
  CHECK(request.action == nycdesk::protocol::HostAudioAction::Mute);
  CHECK_EQ(request.seq, std::uint32_t{1});
  // ★ 点了之后、回包之前，界面不许改：have_state 仍是 false。
  CHECK(!control.snapshot().have_state);

  nycdesk::protocol::HostAudioState reply{};
  reply.seq = 1;
  reply.ok = true;
  reply.muted = false;  // 设备没真的静下来
  control.OnState(reply);
  CHECK(control.snapshot().have_state);
  CHECK(!control.snapshot().muted);

  control.RequestMute(false);
  CHECK(control.TakePending(&request));
  CHECK(request.action == nycdesk::protocol::HostAudioAction::Unmute);
  CHECK_EQ(request.seq, std::uint32_t{2});
}

// 播放中设备消失：AudioClient 必须**自己发现**并停后端、报 AUDIO_NO_DEVICE。
//
// 这是本功能最容易假绿的一条：设备没了之后一帧数据都没有，Submit 根本不会被调用，
// 于是"只看 Submit 返回值"的实现会永远显示正在播放，而且再点一次也起不来（playing_ 没清）。
// 造坏输入的方式：让假后端在 Start 之后把 device_lost 置 true，再问 Poll。
TEST(audio_client_poll_reports_device_lost) {
  FakePlayback backend;
  AudioClient client(&backend);

  AudioState state{};
  state.audio_id = "mic-1";
  state.state = AudioStreamState::Streaming;
  state.sample_rate = 48000;
  state.channels = 1;
  state.asc = {0x11, 0x90};
  client.OnState(state);
  CHECK(client.playing());
  CHECK_EQ(backend.start_calls, 1);

  // 还没丢：Poll 不许无端报错（否则正常播放会被它掀掉）。
  CHECK(!client.Poll());
  CHECK(client.playing());
  CHECK(client.last_error_code().empty());

  backend.device_lost = true;
  CHECK(client.Poll());
  CHECK(!client.playing());
  CHECK_EQ(client.last_error_code(), std::string("AUDIO_NO_DEVICE"));
  // 后端必须被停（设备已经没了，占着不放会让下一次起播拿不到设备）。
  CHECK_EQ(backend.stop_calls, 1);
  // 之后不再重复上报：一条事实只报一次。
  CHECK(!client.Poll());
}

// 老被控端（rev 28）不认识 host_audio：只有"确实有请求在等回包"时才算这条请求被拒。
TEST(host_audio_awaiting_reply_clears_on_state) {
  HostAudioControl control;
  CHECK(!control.HasAwaitingReply());
  control.RequestMute(true);
  CHECK(!control.HasAwaitingReply());  // 只登记、还没发
  nycdesk::protocol::HostAudio request{};
  CHECK(control.TakePending(&request));
  CHECK_EQ(request.action, nycdesk::protocol::HostAudioAction::Mute);
  CHECK(control.HasAwaitingReply());  // 发出去了，等回包

  nycdesk::protocol::HostAudioState state{};
  state.ok = false;
  state.muted = false;
  state.error_code = "HOST_AUDIO_UNSUPPORTED";
  control.OnState(state);
  CHECK(!control.HasAwaitingReply());
  CHECK(control.snapshot().have_state);
  CHECK_EQ(control.snapshot().error_code, std::string("HOST_AUDIO_UNSUPPORTED"));
}

TEST(audio_client_host_mute_unsupported_keeps_button_usable) {
  HostAudioControl control;
  nycdesk::protocol::HostAudioState reply{};
  reply.seq = 0;
  reply.ok = false;
  reply.muted = false;
  reply.error_code = "HOST_AUDIO_UNSUPPORTED";
  reply.message = "this host build has no speaker-mute backend";
  control.OnState(reply);
  const HostAudioControl::Snapshot snapshot = control.snapshot();
  CHECK(snapshot.have_state);
  CHECK(!snapshot.ok);
  // 文案与错误码都要能交到界面：前者给人读，后者给逻辑判「保持可点」。
  CHECK_EQ(snapshot.error_code, std::string("HOST_AUDIO_UNSUPPORTED"));
  CHECK(!snapshot.message.empty());
}
