// 麦克风会话状态机单测（schema_rev 24，NYCD-154）。
//
// 这一份守的四件事，任何一件错了都会让「隐私」或「可诊断」失效：
//   1. 未授权时**绝不**碰后端（设备表都不枚举），状态是 Denied + AUDIO_DENIED，
//      而且再请求一次仍然是 Denied —— 不许自动重试、不许"第二次就放行"；
//   2. 无设备 / 被占用 / 指定设备不存在 三条失败路径各自给出不同错误码
//      （用户的下一步动作不同：换设备 / 关掉占用者 / 换一个 id）；
//   3. 起停迁移与设备释放（隐私设备不能留在后台采着）；
//   4. **推流中设备消失必须转 AUDIO_NO_DEVICE**，而不是继续交静音 —— 这是本轮需求里
//      最容易被"看起来正常"掩盖的一条：对端只看到"一直很安静"。

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "loopback_reject_probe.hpp"
#include "mini_test.hpp"
#include "nycdesk/errors_gen.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/media/audio.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"
#include "nycdesk/session/audio_session.hpp"

namespace {

using nycdesk::Status;
using nycdesk::media::AudioCaptureBackend;
using nycdesk::media::AudioDeviceInfo;
using nycdesk::media::AudioStartOutcome;
using nycdesk::media::PcmBlock;
using nycdesk::protocol::AudioStart;
using nycdesk::protocol::AudioStreamState;
using nycdesk::session::AudioSession;
using nycdesk::session::AudioSessionConfig;

// 可控的假后端：每个失败路径都能单独触发，并记录「有没有被碰过」——
// 「未授权时连枚举都不做」这条断言只能靠计数证明（状态是 Denied 也可能是先枚举再拒）。
class FakeAudioBackend final : public AudioCaptureBackend {
 public:
  Status Enumerate(std::vector<AudioDeviceInfo>* out) override {
    ++enumerate_calls;
    out->clear();
    if (enumerate_fail) {
      return Status::Internal;
    }
    *out = devices;
    return Status::Ok;
  }

  Status Start(const nycdesk::media::AudioCaptureRequest& request, std::uint16_t* actual_rate,
               std::uint8_t* actual_channels, AudioStartOutcome* outcome) override {
    ++start_calls;
    last_request = request;
    *outcome = start_outcome;
    if (start_outcome != AudioStartOutcome::Started) {
      running_ = false;
      return start_outcome == AudioStartOutcome::NoDevice ? Status::NotFound : Status::Internal;
    }
    running_ = true;
    *actual_rate = width_rate;
    *actual_channels = channels;
    return Status::Ok;
  }

  Status Acquire(PcmBlock* out) override {
    if (!running_) {
      return Status::NotFound;
    }
    ++acquire_calls;
    out->data = buffer.data();
    out->frames = static_cast<std::uint32_t>(buffer.size());
    out->timestamp_us = acquire_calls * 10000ull;
    return Status::Ok;
  }

  bool TakeDeviceLost() override {
    if (!device_lost) {
      return false;
    }
    device_lost = false;  // 只报一次：调用方据此确认"这条只处理一回"
    return true;
  }

  bool TakeDefaultChanged() override {
    if (!default_changed) {
      return false;
    }
    default_changed = false;
    return true;
  }

  Status Stop() override {
    running_ = false;
    ++stop_calls;
    return Status::Ok;
  }

  bool running() const override { return running_; }

  std::vector<AudioDeviceInfo> devices;
  AudioStartOutcome start_outcome{AudioStartOutcome::Started};
  nycdesk::media::AudioCaptureRequest last_request{};
  int enumerate_calls{0};
  int start_calls{0};
  int stop_calls{0};
  int acquire_calls{0};
  bool device_lost{false};
  bool default_changed{false};
  bool enumerate_fail{false};
  std::uint16_t width_rate{48000};
  std::uint8_t channels{nycdesk::media::kAudioChannels};
  bool running_{false};
  std::vector<std::int16_t> buffer = std::vector<std::int16_t>(480, 100);
};

AudioDeviceInfo MakeDevice(const std::string& id, bool is_default,
                           nycdesk::media::AudioEndpoint endpoint =
                               nycdesk::media::AudioEndpoint::Capture) {
  AudioDeviceInfo device;
  device.audio_id = id;
  device.name = id + "-name";
  device.is_default = is_default;
  device.endpoint = endpoint;
  return device;
}

AudioStart MakeStart(const std::string& id, std::uint32_t kbps,
                     nycdesk::protocol::AudioSource source = nycdesk::protocol::AudioSource::Mic) {
  AudioStart start{};
  start.audio_id = id;
  start.kbps = kbps;
  start.source = source;
  return start;
}

std::unique_ptr<AudioSession> MakeSession(FakeAudioBackend* backend, bool allowed) {
  AudioSessionConfig config{};
  config.allowed = allowed;
  config.backend = backend;
  return std::make_unique<AudioSession>(config);
}

// ---------------------------------------------------------------------------
// 1) 默认拒绝：不碰后端、AUDIO_DENIED、重试仍是拒绝
// ---------------------------------------------------------------------------
TEST(audio_session_denied_by_default_and_never_retried) {
  FakeAudioBackend backend;
  backend.devices.push_back(MakeDevice("mic-a", true));
  auto session = MakeSession(&backend, /*allowed=*/false);

  const nycdesk::protocol::AudioState first = session->Start(MakeStart("", 64));
  CHECK(first.state == AudioStreamState::Denied);
  CHECK_EQ(first.error_code, std::string("AUDIO_DENIED"));
  // 「不是链路故障、不可重试」：错误码表里的 retryable 位必须是 false。
  CHECK(!nycdesk::protocol::IsRetryable(nycdesk::protocol::ErrorCode::AudioDenied));

  // 未授权时连设备表都不枚举：设备表本身就是隐私。
  CHECK_EQ(backend.enumerate_calls, 0);
  CHECK_EQ(backend.start_calls, 0);

  // 第二次请求仍然是 Denied（没有"重试就把你放行"的路径）。
  const nycdesk::protocol::AudioState second = session->Start(MakeStart("mic-a", 64));
  CHECK(second.state == AudioStreamState::Denied);
  CHECK_EQ(backend.enumerate_calls, 0);
  CHECK_EQ(backend.start_calls, 0);

  std::vector<AudioDeviceInfo> devices;
  CHECK(nycdesk::IsOk(session->ListDevices(&devices)));
  CHECK(devices.empty());
  CHECK_EQ(backend.enumerate_calls, 0);
}

// ---------------------------------------------------------------------------
// 2) 三条失败路径的错误码必须不同
// ---------------------------------------------------------------------------
TEST(audio_session_no_device_vs_unknown_id_vs_busy) {
  {
    FakeAudioBackend backend;  // 枚举成功但一台设备都没有
    auto session = MakeSession(&backend, true);
    const nycdesk::protocol::AudioState state = session->Start(MakeStart("", 64));
    CHECK(state.state == AudioStreamState::Error);
    CHECK_EQ(state.error_code, std::string("AUDIO_NO_DEVICE"));
    CHECK_EQ(backend.start_calls, 0);
  }
  {
    FakeAudioBackend backend;
    backend.devices.push_back(MakeDevice("mic-a", true));
    auto session = MakeSession(&backend, true);
    const nycdesk::protocol::AudioState state = session->Start(MakeStart("mic-missing", 64));
    CHECK(state.state == AudioStreamState::Error);
    CHECK_EQ(state.error_code, std::string("AUDIO_NO_DEVICE"));
    // 指定的设备不存在时**不许**退回默认设备：那等于把「你在跟谁说话」这件事悄悄改了。
    CHECK_EQ(backend.start_calls, 0);
  }
  {
    FakeAudioBackend backend;
    backend.devices.push_back(MakeDevice("mic-a", true));
    backend.start_outcome = AudioStartOutcome::Busy;
    auto session = MakeSession(&backend, true);
    const nycdesk::protocol::AudioState state = session->Start(MakeStart("", 64));
    CHECK(state.state == AudioStreamState::Error);
    CHECK_EQ(state.error_code, std::string("AUDIO_BUSY"));
    CHECK(nycdesk::protocol::IsRetryable(nycdesk::protocol::ErrorCode::AudioBusy));
  }
}

// ---------------------------------------------------------------------------
// 3) 起流参数与释放
// ---------------------------------------------------------------------------
TEST(audio_session_start_reports_actual_params_and_stop_releases) {
  FakeAudioBackend backend;
  backend.devices.push_back(MakeDevice("mic-b", false));
  backend.devices.push_back(MakeDevice("mic-a", true));
  auto session = MakeSession(&backend, true);

  const nycdesk::protocol::AudioState state = session->Start(MakeStart("", 200));
  CHECK(state.state == AudioStreamState::Streaming);
  // 空 id = 系统默认设备（不是"枚举顺序第一台"）：mic-b 排在前面，但 mic-a 才是默认。
  CHECK_EQ(session->active_audio_id(), std::string("mic-a"));
  CHECK_EQ(static_cast<unsigned>(state.sample_rate), 48000u);
  CHECK_EQ(static_cast<unsigned>(state.channels), 2u);
  // 码率夹到上限 192（2026-12-15 立体声 128 默认、上限 192）：请求 200 不许原样回报。
  CHECK_EQ(static_cast<unsigned>(state.kbps), 192u);
  CHECK_EQ(static_cast<unsigned>(state.frame_ms), 21u);
  // 失败态才带错误码：成功状态带一条 INTERNAL 会让客户端显示成失败。
  CHECK(state.error_code.empty());
  CHECK(backend.running());

  PcmBlock block{};
  CHECK(nycdesk::IsOk(session->Acquire(&block)));
  CHECK_EQ(static_cast<unsigned>(block.frames), 480u);

  const nycdesk::protocol::AudioState stopped = session->Stop("user_toggle");
  CHECK(stopped.state == AudioStreamState::Stopped);
  CHECK_EQ(stopped.audio_id, std::string("mic-a"));
  CHECK(!backend.running());
  CHECK_EQ(backend.stop_calls, 1);

  // 停了之后取帧是 NotFound（不是错误）：调用方据此跳过这一拍。
  PcmBlock after{};
  CHECK_EQ(session->Acquire(&after), Status::NotFound);

  // 幂等：再停一次仍然回 stopped，不会多关一次设备。
  const nycdesk::protocol::AudioState again = session->Stop("again");
  CHECK(again.state == AudioStreamState::Stopped);
  CHECK_EQ(backend.stop_calls, 1);
}

// ---------------------------------------------------------------------------
// 4) 推流中设备消失：AUDIO_NO_DEVICE，只报一次，之后不再出数据
// ---------------------------------------------------------------------------
TEST(audio_session_device_lost_is_reported_not_papered_over_with_silence) {
  FakeAudioBackend backend;
  backend.devices.push_back(MakeDevice("mic-a", true));
  auto session = MakeSession(&backend, true);
  CHECK(session->Start(MakeStart("", 64)).state == AudioStreamState::Streaming);

  PcmBlock block{};
  CHECK(nycdesk::IsOk(session->Acquire(&block)));

  // 设备被拔掉：后端给出信号。
  backend.device_lost = true;
  nycdesk::protocol::AudioState lost{};
  CHECK(session->TakeDeviceLost(&lost));
  CHECK(lost.state == AudioStreamState::Error);
  CHECK_EQ(lost.error_code, std::string("AUDIO_NO_DEVICE"));
  CHECK_EQ(lost.audio_id, std::string("mic-a"));
  CHECK(!session->streaming());
  CHECK(!backend.running());

  // 只报一次：第二次问没有这件事（否则宿主会每拍发一条 audio_state）。
  nycdesk::protocol::AudioState second{};
  CHECK(!session->TakeDeviceLost(&second));

  // 设备没了之后**不许**继续交数据（也就不可能有"静音帧"被当成正常数据发出去）。
  PcmBlock after{};
  CHECK_EQ(session->Acquire(&after), Status::NotFound);
  CHECK_EQ(backend.acquire_calls, 1);
}

// ---------------------------------------------------------------------------
// 5) 换设备：先停旧的，不隐式并存两路
// ---------------------------------------------------------------------------
TEST(audio_session_switch_device_stops_old_one_first) {
  FakeAudioBackend backend;
  backend.devices.push_back(MakeDevice("mic-a", true));
  backend.devices.push_back(MakeDevice("mic-b", false));
  auto session = MakeSession(&backend, true);
  CHECK(session->Start(MakeStart("mic-a", 64)).state == AudioStreamState::Streaming);
  CHECK_EQ(backend.start_calls, 1);

  const nycdesk::protocol::AudioState switched = session->Start(MakeStart("mic-b", 64));
  CHECK(switched.state == AudioStreamState::Streaming);
  CHECK_EQ(switched.audio_id, std::string("mic-b"));
  CHECK_EQ(backend.stop_calls, 1);
  CHECK_EQ(backend.start_calls, 2);

  // 同一台再请求一次是幂等的：不重开设备（重开会让对端音频断一下）。
  const nycdesk::protocol::AudioState idempotent = session->Start(MakeStart("mic-b", 64));
  CHECK(idempotent.state == AudioStreamState::Streaming);
  CHECK_EQ(backend.start_calls, 2);
}


// ---------------------------------------------------------------------------
// 7) 扬声器 loopback（schema_rev 36 的 source，NYCD-433 任务 B PR-2）：类型路由与
//    幂等口径 —— 空 id 表示「该类型的默认设备」，类型变了必须先停再开。
// ---------------------------------------------------------------------------
TEST(audio_session_loopback_starts_render_device) {
  FakeAudioBackend backend;
  backend.devices.push_back(MakeDevice("mic-a", true));
  backend.devices.push_back(MakeDevice("spk-a", true, nycdesk::media::AudioEndpoint::Render));
  auto session = MakeSession(&backend, true);
  const nycdesk::protocol::AudioState state =
      session->Start(MakeStart("", 64, nycdesk::protocol::AudioSource::Loopback));
  CHECK(state.state == AudioStreamState::Streaming);
  CHECK_EQ(state.audio_id, std::string("spk-a"));
  CHECK(backend.last_request.endpoint == nycdesk::media::AudioEndpoint::Render);
}

TEST(audio_session_loopback_rejects_mic_device_id) {
  FakeAudioBackend backend;
  backend.devices.push_back(MakeDevice("mic-a", true));
  backend.devices.push_back(MakeDevice("spk-a", true, nycdesk::media::AudioEndpoint::Render));
  auto session = MakeSession(&backend, true);
  // id 指向麦克风、source 说要扬声器：类型不一致必须报「没这台设备」，不许悄悄
  // 开成麦克风（用户会以为在听对方房间，实际在听对方的麦克风）。
  const nycdesk::protocol::AudioState state =
      session->Start(MakeStart("mic-a", 64, nycdesk::protocol::AudioSource::Loopback));
  CHECK(state.state == AudioStreamState::Error);
  CHECK_EQ(backend.start_calls, 0);
}

TEST(audio_session_switch_type_stops_old_one_first) {
  FakeAudioBackend backend;
  backend.devices.push_back(MakeDevice("mic-a", true));
  backend.devices.push_back(MakeDevice("spk-a", true, nycdesk::media::AudioEndpoint::Render));
  auto session = MakeSession(&backend, true);
  CHECK(session->Start(MakeStart("mic-a", 64)).state == AudioStreamState::Streaming);

  // 听扬声器（空 id = 该类型默认）：先停麦克风再开扬声器，不隐式并存两路。
  const nycdesk::protocol::AudioState switched =
      session->Start(MakeStart("", 64, nycdesk::protocol::AudioSource::Loopback));
  CHECK(switched.state == AudioStreamState::Streaming);
  CHECK_EQ(backend.stop_calls, 1);
  CHECK_EQ(backend.start_calls, 2);
  CHECK(backend.last_request.endpoint == nycdesk::media::AudioEndpoint::Render);

  // 同类型空 id 再请求一次是幂等的：不重开设备。
  const nycdesk::protocol::AudioState idempotent =
      session->Start(MakeStart("", 64, nycdesk::protocol::AudioSource::Loopback));
  CHECK(idempotent.state == AudioStreamState::Streaming);
  CHECK_EQ(backend.start_calls, 2);
}

// ---------------------------------------------------------------------------
// 7b) 默认设备跟随（PR-2 复核 medium 1）：空 id 保留「跟随默认」语义，默认变化→停旧开新；
//     显式 id 不跟随；默认设备消失→AUDIO_NO_DEVICE。
// ---------------------------------------------------------------------------
TEST(audio_session_follow_default_restarts_on_default_change) {
  FakeAudioBackend backend;
  backend.devices.push_back(MakeDevice("spk-a", true, nycdesk::media::AudioEndpoint::Render));
  backend.devices.push_back(MakeDevice("spk-b", false, nycdesk::media::AudioEndpoint::Render));
  auto session = MakeSession(&backend, true);
  const nycdesk::protocol::AudioState started =
      session->Start(MakeStart("", 64, nycdesk::protocol::AudioSource::Loopback));
  CHECK(started.state == AudioStreamState::Streaming);
  CHECK_EQ(started.audio_id, std::string("spk-a"));
  CHECK(backend.last_request.follow_default);
  CHECK_EQ(backend.start_calls, 1);

  // 系统默认切到 spk-b（旧端点仍在）：必须停旧开新，而不是继续采 spk-a。
  backend.devices[0].is_default = false;
  backend.devices[1].is_default = true;
  backend.default_changed = true;
  nycdesk::protocol::AudioState changed{};
  CHECK(session->TakeDefaultChanged(&changed));
  CHECK(changed.state == AudioStreamState::Streaming);
  CHECK_EQ(changed.audio_id, std::string("spk-b"));
  CHECK_EQ(backend.stop_calls, 1);
  CHECK_EQ(backend.start_calls, 2);
  CHECK(backend.last_request.follow_default);
  CHECK(backend.last_request.endpoint == nycdesk::media::AudioEndpoint::Render);

  // 只报一次：第二次问没有这件事（否则宿主会每拍发一条 audio_state）。
  nycdesk::protocol::AudioState again{};
  CHECK(!session->TakeDefaultChanged(&again));
}

TEST(audio_session_explicit_device_does_not_follow_default) {
  FakeAudioBackend backend;
  backend.devices.push_back(MakeDevice("spk-a", true, nycdesk::media::AudioEndpoint::Render));
  auto session = MakeSession(&backend, true);
  CHECK(session->Start(MakeStart("spk-a", 64, nycdesk::protocol::AudioSource::Loopback)).state ==
        AudioStreamState::Streaming);
  CHECK(!backend.last_request.follow_default);
  backend.default_changed = true;
  nycdesk::protocol::AudioState changed{};
  CHECK(!session->TakeDefaultChanged(&changed));
  CHECK_EQ(backend.start_calls, 1);
}

TEST(audio_session_follow_default_reports_no_device_when_default_vanishes) {
  FakeAudioBackend backend;
  backend.devices.push_back(MakeDevice("spk-a", true, nycdesk::media::AudioEndpoint::Render));
  auto session = MakeSession(&backend, true);
  CHECK(session->Start(MakeStart("", 64, nycdesk::protocol::AudioSource::Loopback)).state ==
        AudioStreamState::Streaming);
  backend.devices.clear();
  backend.default_changed = true;
  nycdesk::protocol::AudioState changed{};
  CHECK(session->TakeDefaultChanged(&changed));
  CHECK(changed.state == AudioStreamState::Error);
  CHECK_EQ(changed.error_code, std::string("AUDIO_NO_DEVICE"));
  CHECK_EQ(changed.message, std::string("no speaker on this host"));
  CHECK(!session->streaming());
  CHECK_EQ(backend.stop_calls, 1);
}

// ---------------------------------------------------------------------------
// 7c) loopback 失败文案必须说实际来源（PR-2 复核 low 4）：主控端面板原样显示
//     audio.message，写「microphone」会让用户去查一支没被请求的麦克风。
// ---------------------------------------------------------------------------
TEST(audio_session_loopback_messages_name_speaker) {
  {
    FakeAudioBackend backend;
    auto session = MakeSession(&backend, false);
    const nycdesk::protocol::AudioState denied =
        session->Start(MakeStart("", 64, nycdesk::protocol::AudioSource::Loopback));
    CHECK(denied.state == AudioStreamState::Denied);
    CHECK(denied.message.find("speaker loopback") != std::string::npos);
    CHECK(denied.message.find("microphone") == std::string::npos);
  }
  {
    FakeAudioBackend backend;
    backend.enumerate_fail = true;
    auto session = MakeSession(&backend, true);
    const nycdesk::protocol::AudioState failed =
        session->Start(MakeStart("", 64, nycdesk::protocol::AudioSource::Loopback));
    CHECK(failed.state == AudioStreamState::Error);
    CHECK(failed.message.find("speaker enumeration failed") != std::string::npos);
  }
  {
    FakeAudioBackend backend;
    backend.devices.push_back(MakeDevice("spk-a", true, nycdesk::media::AudioEndpoint::Render));
    backend.start_outcome = AudioStartOutcome::Failed;
    auto session = MakeSession(&backend, true);
    const nycdesk::protocol::AudioState failed =
        session->Start(MakeStart("", 64, nycdesk::protocol::AudioSource::Loopback));
    CHECK(failed.state == AudioStreamState::Error);
    CHECK(failed.message.find("speaker loopback start failed") != std::string::npos);
  }
  {
    FakeAudioBackend backend;
    backend.devices.push_back(MakeDevice("spk-a", true, nycdesk::media::AudioEndpoint::Render));
    backend.start_outcome = AudioStartOutcome::Denied;
    auto session = MakeSession(&backend, true);
    const nycdesk::protocol::AudioState denied =
        session->Start(MakeStart("", 64, nycdesk::protocol::AudioSource::Loopback));
    CHECK(denied.state == AudioStreamState::Denied);
    CHECK(denied.message.find("speaker loopback access is blocked") != std::string::npos);
  }
  {
    FakeAudioBackend backend;
    backend.devices.push_back(MakeDevice("spk-a", true, nycdesk::media::AudioEndpoint::Render));
    auto session = MakeSession(&backend, true);
    CHECK(session->Start(MakeStart("", 64, nycdesk::protocol::AudioSource::Loopback)).state ==
          AudioStreamState::Streaming);
    backend.device_lost = true;
    nycdesk::protocol::AudioState lost{};
    CHECK(session->TakeDeviceLost(&lost));
    CHECK(lost.message.find("speaker disappeared") != std::string::npos);
    CHECK(lost.message.find("microphone") == std::string::npos);
  }
  {
    FakeAudioBackend backend;
    backend.devices.push_back(MakeDevice("mic-a", true));
    auto session = MakeSession(&backend, true);
    CHECK(session->Start(MakeStart("", 64)).state == AudioStreamState::Streaming);
    backend.device_lost = true;
    nycdesk::protocol::AudioState lost{};
    CHECK(session->TakeDeviceLost(&lost));
    CHECK(lost.message.find("microphone disappeared") != std::string::npos);
  }
}

// ---------------------------------------------------------------------------
// 6) 线上的判别：audio_* 与 camera_* / lock_state 不许互相吃
// ---------------------------------------------------------------------------
TEST(audio_session_messages_do_not_collide_with_camera_or_lock_state) {
  nycdesk::protocol::AudioState state{};
  state.state = AudioStreamState::Streaming;
  state.audio_id = "mic-a";
  state.sample_rate = 48000;
  state.channels = 1;
  state.kbps = 64;
  state.frame_ms = 21;
  state.asc = {0x11, 0x88};
  const std::string state_text = nycdesk::protocol::EncodeAudioState(state);
  nycdesk::json::Value state_root;
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(state_text, &state_root)));
  CHECK(nycdesk::protocol::IsAudioStateJson(state_root));
  // 两条流的 state 取值同名，只有 audio_id 能分开它们：判成摄像头状态会让主控端把
  // 「对方没允许开麦克风」显示成「摄像头被拒绝」。
  CHECK(!nycdesk::protocol::IsCameraStateJson(state_root));
  // audio_state 也带 kbps（数值字段恒写出）：start 判别器必须排除 state，否则状态推送
  // 会被当成「本端发起麦克风请求」（NYCD-350 F-03）。
  CHECK(!nycdesk::protocol::IsAudioStartJson(state_root));
  CHECK(!nycdesk::protocol::IsCameraStartJson(state_root));

  nycdesk::protocol::AudioList list{};
  list.allowed = true;
  nycdesk::protocol::AudioDevice device{};
  device.audio_id = "mic-a";
  device.is_default = true;
  list.devices.push_back(device);
  const std::string list_text = nycdesk::protocol::EncodeAudioList(list);
  nycdesk::json::Value list_root;
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(list_text, &list_root)));
  CHECK(nycdesk::protocol::IsAudioListJson(list_root));
  CHECK(!nycdesk::protocol::IsCameraListJson(list_root));

  // audio_start 的 audio_id 为空时线上**没有**这个键（生成器省略空串），所以判据只能靠
  // kbps。这里两种形态都必须被认出、且都不许被当成 stop。
  nycdesk::protocol::AudioStart start{};
  start.audio_id = "mic-a";
  start.kbps = 64;
  nycdesk::json::Value start_root;
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(nycdesk::protocol::EncodeAudioStart(start),
                                           &start_root)));
  CHECK(nycdesk::protocol::IsAudioStartJson(start_root));
  CHECK(!nycdesk::protocol::IsAudioStopJson(start_root));
  CHECK(!nycdesk::protocol::IsCameraStartJson(start_root));

  nycdesk::protocol::AudioStart plain{};
  plain.kbps = 64;
  nycdesk::json::Value plain_root;
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(nycdesk::protocol::EncodeAudioStart(plain),
                                           &plain_root)));
  CHECK(nycdesk::protocol::IsAudioStartJson(plain_root));
  CHECK(!nycdesk::protocol::IsAudioStopJson(plain_root));

  nycdesk::protocol::AudioStop stop{};
  stop.audio_id = "mic-a";
  const std::string stop_text = nycdesk::protocol::EncodeAudioStop(stop);
  nycdesk::json::Value stop_root;
  CHECK(nycdesk::IsOk(nycdesk::json::Parse(stop_text, &stop_root)));
  CHECK(nycdesk::protocol::IsAudioStopJson(stop_root));
  CHECK(!nycdesk::protocol::IsAudioStartJson(stop_root));
  CHECK(!nycdesk::protocol::IsCameraStopJson(stop_root));
}

// ---------------------------------------------------------------------------
// 8) 新主控端 + 旧被控端（PR-2 复核 medium 2）：客户端消费 audio_list，对端 render=0
//    时拒绝 Loopback 并给明确文案，绝不静默听成麦克风（宿主 start_calls 必须为 0）。
// ---------------------------------------------------------------------------
TEST(audio_session_client_rejects_loopback_when_peer_has_no_render) {
  nycdesk::test::ProbeCaptureBackend cli_backend;
  const nycdesk::test::LoopbackRejectOutcome cli =
      nycdesk::test::RunLoopbackAgainstCaptureOnlyHost(&cli_backend, false,
                                                       "audio-loopback-reject-cli");
  CHECK(cli.status == Status::NotSupported);
  CHECK_EQ(cli_backend.start_calls, 0);
  CHECK(cli_backend.enumerate_calls > 0);
  CHECK(cli.log.find("audio_list allowed=1 devices=1 render=0") != std::string::npos);
  CHECK(cli.log.find("audio_list_rx") != std::string::npos);
  CHECK(cli.log.find("audio_loopback_rejected reason=no_render") != std::string::npos);
  CHECK(cli.log.find("被控端没有可用的扬声器端点") != std::string::npos);

  nycdesk::test::ProbeCaptureBackend control_backend;
  const nycdesk::test::LoopbackRejectOutcome control =
      nycdesk::test::RunLoopbackAgainstCaptureOnlyHost(&control_backend, true,
                                                       "audio-loopback-reject-control");
  CHECK_EQ(control_backend.start_calls, 0);
  CHECK(control.control_state_seen);
  CHECK(control.control_state == AudioStreamState::Error);
  CHECK_EQ(control.control_code, std::string("CAPABILITY_UNSUPPORTED"));
  CHECK_EQ(control.control_message,
           std::string("被控端没有可用的扬声器端点（可能没有扬声器，或版本过旧不支持扬声器转发）"));
  CHECK(control.log.find("audio_list_rx") != std::string::npos);
  CHECK(control.log.find("audio_loopback_rejected reason=no_render") != std::string::npos);
}

// 未授权（--allow-audio 未开）与「没有扬声器」必须分开报：前者该去开授权，后者才谈
// 扬声器/版本（PR-2 复核 medium 2）。
TEST(audio_session_client_reports_audio_not_allowed_for_loopback) {
  nycdesk::test::ProbeCaptureBackend cli_backend;
  const nycdesk::test::LoopbackRejectOutcome cli =
      nycdesk::test::RunLoopbackAgainstCaptureOnlyHost(&cli_backend, false,
                                                       "audio-loopback-not-allowed-cli",
                                                       /*allow_audio=*/false);
  CHECK(cli.status == Status::NotSupported);
  CHECK_EQ(cli_backend.start_calls, 0);
  CHECK_EQ(cli_backend.enumerate_calls, 0);
  CHECK(cli.log.find("audio_list allowed=0 devices=0 render=0") != std::string::npos);
  CHECK(cli.log.find("audio_loopback_rejected reason=not_allowed") != std::string::npos);
  CHECK(cli.log.find("被控端没有允许使用音频（--allow-audio）") != std::string::npos);
  CHECK(cli.log.find("被控端版本过旧") == std::string::npos);

  nycdesk::test::ProbeCaptureBackend control_backend;
  const nycdesk::test::LoopbackRejectOutcome control =
      nycdesk::test::RunLoopbackAgainstCaptureOnlyHost(&control_backend, true,
                                                       "audio-loopback-not-allowed-control",
                                                       /*allow_audio=*/false);
  CHECK_EQ(control_backend.start_calls, 0);
  CHECK(control.control_state_seen);
  CHECK(control.control_state == AudioStreamState::Error);
  CHECK_EQ(control.control_code, std::string("AUDIO_DENIED"));
  CHECK_EQ(control.control_message, std::string("被控端没有允许使用音频（--allow-audio）"));
  CHECK(control.log.find("audio_loopback_rejected reason=not_allowed") != std::string::npos);
}

// mic 推流中请求 loopback 被拒：必须停掉当前 mic 流与本机播放，不能界面 failed 还在响
// （PR-2 复核 medium 3）。
TEST(audio_session_client_stops_mic_when_loopback_rejected) {
  nycdesk::test::ProbeCaptureBackend backend;
  const nycdesk::test::LoopbackRejectOutcome outcome =
      nycdesk::test::RunLoopbackAgainstCaptureOnlyHost(&backend, true,
                                                       "audio-loopback-mic-then-reject",
                                                       /*allow_audio=*/true,
                                                       /*start_mic_first=*/true);
  CHECK_EQ(backend.start_calls, 1);
  CHECK(backend.stop_calls >= 1);
  CHECK(outcome.playback_start_calls >= 1);
  CHECK(outcome.playback_stop_calls >= 1);
  CHECK(!outcome.playback_running);
  CHECK(outcome.control_state_seen);
  CHECK(outcome.control_state == AudioStreamState::Error);
  CHECK_EQ(outcome.control_code, std::string("CAPABILITY_UNSUPPORTED"));
  CHECK_EQ(outcome.control_message,
           std::string("被控端没有可用的扬声器端点（可能没有扬声器，或版本过旧不支持扬声器转发）"));
  CHECK(outcome.log.find("audio_stop_sent audio_id=mic-a") != std::string::npos);
  CHECK(outcome.log.find("audio_stop audio_id=mic-a") != std::string::npos);
  CHECK(outcome.log.find("audio_loopback_rejected reason=no_render") != std::string::npos);
}

}  // namespace
