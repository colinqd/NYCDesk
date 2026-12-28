// 麦克风会话状态机实现（schema_rev 24）。
//
// 与 camera_session.cpp 逐段对应：同意 → 幂等 → 设备解析 → 夹取 → 起流 → 失败分类。
// 三处刻意不同，理由都写在这里：
//   1. 没有带宽降档（见头文件）；
//   2. 起流后多一个「设备消失」的出口（TakeDeviceLost），宁可变 Error 也不许发静音；
//   3. 失败分类里 Busy 的来源是独占占用（WASAPI 共享模式通常撞不到，但会议软件的
//      独占流会），所以它保留 retryable。

#include "nycdesk/session/audio_session.hpp"

#include <algorithm>
#include <utility>

#include "nycdesk/errors_gen.hpp"
#include "nycdesk/media/audio_encoder.hpp"
#include "nycdesk/session/stream_backend.hpp"

namespace nycdesk {
namespace session {

namespace {

const AudioDeviceInfo* PickDefaultDevice(const std::vector<AudioDeviceInfo>& devices,
                                         media::AudioEndpoint endpoint) {
  const AudioDeviceInfo* first = nullptr;
  for (const AudioDeviceInfo& item : devices) {
    if (item.endpoint != endpoint) {
      continue;
    }
    if (first == nullptr) {
      first = &item;
    }
    if (item.is_default) {
      return &item;
    }
  }
  return first;
}

}  // namespace

AudioSession::AudioSession(AudioSessionConfig config) : config_(config) {}

Status AudioSession::ListDevices(std::vector<AudioDeviceInfo>* out) const {
  return ListGatedDevices(config_.allowed, config_.backend, out);
}

protocol::AudioState AudioSession::MakeState(protocol::AudioStreamState state,
                                             protocol::ErrorCode error,
                                             std::string message) const {
  protocol::AudioState out{};
  out.state = state;
  out.audio_id = active_audio_id_;
  out.sample_rate = sample_rate_;
  out.channels = channels_;
  out.kbps = kbps_;
  out.frame_ms = static_cast<std::uint16_t>(media::kAacFrameSamples * 1000u /
                                            std::max<std::uint16_t>(1, sample_rate_));
  // 只有失败态才带错误码：成功状态带一条 INTERNAL 会让客户端把它显示成失败。
  if (state == protocol::AudioStreamState::Error ||
      state == protocol::AudioStreamState::Denied) {
    out.error_code = std::string(protocol::ErrorCodeName(error));
  }
  out.message = std::move(message);
  return out;
}

void AudioSession::ResetToStopped() {
  state_ = protocol::AudioStreamState::Stopped;
  active_audio_id_.clear();
  active_endpoint_ = media::AudioEndpoint::Capture;
  following_default_ = false;
  last_error_ = protocol::ErrorCode::Internal;
}

protocol::AudioState AudioSession::BeginCapture(const AudioDeviceInfo& device,
                                                media::AudioEndpoint endpoint,
                                                bool follow_default) {
  // 先停旧设备：麦克风在独占模式驱动上是独占资源，共享模式下重开也要先释放上一次的
  // 捕获客户端，否则某些驱动会把新流报成 Busy。
  StopIfRunning(config_.backend);
  state_ = protocol::AudioStreamState::Starting;
  active_audio_id_ = device.audio_id;
  active_endpoint_ = endpoint;
  following_default_ = follow_default;
  media::AudioCaptureRequest capture{};
  capture.audio_id = device.audio_id;
  capture.sample_rate = media::kAudioSampleRate;
  capture.channels = media::kAudioChannels;
  capture.endpoint = endpoint;
  capture.follow_default = follow_default;
  std::uint16_t actual_rate = capture.sample_rate;
  std::uint8_t actual_channels = capture.channels;
  AudioStartOutcome outcome = AudioStartOutcome::Failed;
  const Status started =
      config_.backend->Start(capture, &actual_rate, &actual_channels, &outcome);
  if (!IsOk(started) || outcome != AudioStartOutcome::Started) {
    state_ = outcome == AudioStartOutcome::Denied ? protocol::AudioStreamState::Denied
                                                  : protocol::AudioStreamState::Error;
    if (outcome == AudioStartOutcome::NoDevice) {
      last_error_ = protocol::ErrorCode::AudioNoDevice;
    } else if (outcome == AudioStartOutcome::Busy) {
      last_error_ = protocol::ErrorCode::AudioBusy;
    } else if (outcome == AudioStartOutcome::Denied) {
      last_error_ = protocol::ErrorCode::AudioDenied;
    } else {
      last_error_ = protocol::ErrorCode::CaptureFailed;
    }
    const bool loopback = endpoint == media::AudioEndpoint::Render;
    return MakeState(state_, last_error_,
                     state_ == protocol::AudioStreamState::Denied
                         ? (loopback ? "speaker loopback access is blocked on this host"
                                     : "microphone access is blocked on this host")
                         : (loopback ? "speaker loopback start failed"
                                     : "microphone start failed"));
  }
  sample_rate_ = actual_rate != 0 ? actual_rate : capture.sample_rate;
  channels_ = actual_channels != 0 ? actual_channels : capture.channels;
  state_ = protocol::AudioStreamState::Streaming;
  last_error_ = protocol::ErrorCode::Internal;
  return MakeState(protocol::AudioStreamState::Streaming, protocol::ErrorCode::Internal, "");
}

protocol::AudioState AudioSession::Start(const protocol::AudioStart& request) {
  // source（schema_rev 36，NYCD-433 任务 B PR-2）：Mic = 麦克风（既有语义）；
  // Loopback = 扬声器 loopback（采被控端正在播放的声音转发）。两类设备在同一个
  // 后端的设备表里，靠 endpoint 字段区分——解析设备时必须按类型过滤，否则
  // 「听扬声器」可能悄悄开成一台麦克风。
  const bool loopback = request.source == protocol::AudioSource::Loopback;
  const media::AudioEndpoint wanted_endpoint =
      loopback ? media::AudioEndpoint::Render : media::AudioEndpoint::Capture;
  // 1) 同意：这是被控端的显式授权，与系统隐私开关、设备占用都不是一件事。
  if (!config_.allowed) {
    active_audio_id_ = request.audio_id;
    state_ = protocol::AudioStreamState::Denied;
    last_error_ = protocol::ErrorCode::AudioDenied;
    return MakeState(protocol::AudioStreamState::Denied, protocol::ErrorCode::AudioDenied,
                     loopback ? "speaker loopback is not allowed on this host (start with --allow-audio)"
                              : "microphone is not allowed on this host (start with --allow-audio)");
  }
  if (config_.backend == nullptr) {
    active_audio_id_ = request.audio_id;
    state_ = protocol::AudioStreamState::Error;
    last_error_ = protocol::ErrorCode::AudioNoDevice;
    return MakeState(protocol::AudioStreamState::Error, protocol::ErrorCode::AudioNoDevice,
                     "this platform build has no audio capture backend");
  }

  // 2) 已在推流：同一台设备且同类型就是幂等回当前状态；另一台或另一类型则先停旧的
  //    （不隐式并存两路）。类型也算「另一台」：麦克风推流中收到听扬声器，先停再开新类型。
  //    「跟随默认」与「显式 id」也是两种模式：显式 id 切回空 id 必须重开才能注册默认跟随。
  if (streaming()) {
    const bool same_device = request.audio_id.empty()
                                 ? following_default_
                                 : (!following_default_ && request.audio_id == active_audio_id_);
    if (same_device && active_endpoint_ == wanted_endpoint) {
      return MakeState(protocol::AudioStreamState::Streaming, protocol::ErrorCode::Internal, "");
    }
    (void)config_.backend->Stop();
    state_ = protocol::AudioStreamState::Stopped;
    following_default_ = false;
  }

  // 3) 设备解析。空 id = 该类型的系统默认设备；显式 id 必须存在且**类型一致** ——
  //    猜一台别的设备比报错更坏（用户会以为自己在传另一支麦克风的声音）。
  std::vector<AudioDeviceInfo> devices;
  const Status listed = config_.backend->Enumerate(&devices);
  if (!IsOk(listed)) {
    state_ = protocol::AudioStreamState::Error;
    active_audio_id_ = request.audio_id;
    last_error_ = protocol::ErrorCode::AudioNoDevice;
    return MakeState(protocol::AudioStreamState::Error, protocol::ErrorCode::AudioNoDevice,
                     loopback ? "speaker enumeration failed" : "microphone enumeration failed");
  }
  const AudioDeviceInfo* device = nullptr;
  if (request.audio_id.empty()) {
    // 该类型的默认设备优先；没有标默认的（部分驱动不报）就退回该类型第一台。
    device = PickDefaultDevice(devices, wanted_endpoint);
    if (device == nullptr) {
      state_ = protocol::AudioStreamState::Error;
      active_audio_id_ = request.audio_id;
      last_error_ = protocol::ErrorCode::AudioNoDevice;
      return MakeState(protocol::AudioStreamState::Error, protocol::ErrorCode::AudioNoDevice,
                       loopback ? "no speaker on this host" : "no microphone on this host");
    }
  } else {
    const auto match = std::find_if(devices.begin(), devices.end(),
                                    [&request, wanted_endpoint](const AudioDeviceInfo& item) {
                                      return item.audio_id == request.audio_id &&
                                             item.endpoint == wanted_endpoint;
                                    });
    if (match == devices.end()) {
      state_ = protocol::AudioStreamState::Error;
      active_audio_id_ = request.audio_id;
      last_error_ = protocol::ErrorCode::AudioNoDevice;
      return MakeState(protocol::AudioStreamState::Error, protocol::ErrorCode::AudioNoDevice,
                       loopback ? "requested speaker is not present"
                                : "requested microphone is not present");
    }
    device = &*match;
  }

  // 4) 请求值夹取：码率按策略上限。采样率/声道数是产品口径，不接受请求覆盖
  //    （客户端拿到的数值以 audio_state 为准，不是以它请求的为准）。
  kbps_ = media::ClampAudioKbps(request.kbps);
  return BeginCapture(*device, wanted_endpoint, request.audio_id.empty());
}

protocol::AudioState AudioSession::Stop(const std::string& reason) {
  // 幂等：没在推流也回 stopped（调用方据此确认设备已释放）。
  StopIfRunning(config_.backend);
  following_default_ = false;
  const std::string stopped_id = active_audio_id_;
  state_ = protocol::AudioStreamState::Stopped;
  protocol::AudioState out{};
  out.state = protocol::AudioStreamState::Stopped;
  out.audio_id = stopped_id;
  out.message = reason;
  active_audio_id_.clear();
  last_error_ = protocol::ErrorCode::Internal;
  return out;
}

Status AudioSession::Acquire(PcmBlock* block) {
  if (block == nullptr) {
    return Status::InvalidArgument;
  }
  if (!streaming() || config_.backend == nullptr) {
    return Status::NotFound;
  }
  return config_.backend->Acquire(block);
}

bool AudioSession::TakeDeviceLost(protocol::AudioState* out) {
  if (!streaming() || config_.backend == nullptr) {
    return false;
  }
  if (!config_.backend->TakeDeviceLost()) {
    return false;
  }
  // 设备没了：释放句柄、进入终态。**不重开、不重选设备** —— 系统默认设备一拔可能
  // 切到另一支麦克风上，静默换源等于把「你在跟谁说话」这件事实悄悄改了。
  (void)config_.backend->Stop();
  const bool loopback = active_endpoint_ == media::AudioEndpoint::Render;
  const std::string lost_id = active_audio_id_;
  state_ = protocol::AudioStreamState::Error;
  last_error_ = protocol::ErrorCode::AudioNoDevice;
  following_default_ = false;
  if (out != nullptr) {
    *out = MakeState(protocol::AudioStreamState::Error, protocol::ErrorCode::AudioNoDevice,
                     loopback ? "speaker disappeared during streaming"
                              : "microphone disappeared during streaming");
    out->audio_id = lost_id;
  }
  active_audio_id_.clear();
  return true;
}

bool AudioSession::TakeDefaultChanged(protocol::AudioState* out) {
  if (!streaming() || config_.backend == nullptr || !following_default_) {
    return false;
  }
  if (!config_.backend->TakeDefaultChanged()) {
    return false;
  }
  const bool loopback = active_endpoint_ == media::AudioEndpoint::Render;
  std::vector<AudioDeviceInfo> devices;
  const Status listed = config_.backend->Enumerate(&devices);
  const AudioDeviceInfo* device = nullptr;
  if (IsOk(listed)) {
    // 与 Start 同一口径：默认设备优先；部分驱动不报 is_default 时退回该类型第一台。
    device = PickDefaultDevice(devices, active_endpoint_);
  }
  if (device == nullptr) {
    (void)config_.backend->Stop();
    const std::string lost_id = active_audio_id_;
    state_ = protocol::AudioStreamState::Error;
    last_error_ = protocol::ErrorCode::AudioNoDevice;
    following_default_ = false;
    active_audio_id_.clear();
    if (out != nullptr) {
      *out = MakeState(protocol::AudioStreamState::Error, protocol::ErrorCode::AudioNoDevice,
                       loopback ? "no speaker on this host" : "no microphone on this host");
      out->audio_id = lost_id;
    }
    return true;
  }
  const protocol::AudioState state = BeginCapture(*device, active_endpoint_, true);
  if (out != nullptr) {
    *out = state;
  }
  return true;
}

void AudioSession::Shutdown() {
  StopIfRunning(config_.backend);
  ResetToStopped();
}

}  // namespace session
}  // namespace nycdesk
