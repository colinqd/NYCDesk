// 主控端音频：请求队列 / 静音状态 / 播放状态机的唯一实现（schema_rev 29，COL-255）。

#include "nycdesk/session/audio_client.hpp"

#include <utility>

#include "nycdesk/errors_gen.hpp"

namespace nycdesk {
namespace session {
namespace {

std::string CodeName(protocol::ErrorCode code) {
  return std::string(protocol::ErrorCodeName(code));
}

}  // namespace

void AudioControl::RequestStart(const AudioRequest& request) {
  std::lock_guard<std::mutex> lock(mutex_);
  // 同一把锁里写参数与"待发送"标志：会话线程不许拿到上一组参数却以为是这一次的。
  request_ = request;
  request_.start = true;
  pending_ = true;
}

void AudioControl::RequestStop() {
  std::lock_guard<std::mutex> lock(mutex_);
  request_ = AudioRequest{};
  request_.start = false;
  pending_ = true;
}

bool AudioControl::TakePending(AudioRequest* out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!pending_) {
    return false;
  }
  pending_ = false;
  if (out != nullptr) {
    *out = request_;
  }
  return true;
}

void AudioControl::MarkPending() {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_ = true;
}

void AudioControl::SetStatus(protocol::AudioStreamState state, const std::string& error_code,
                             const std::string& message) {
  std::lock_guard<std::mutex> lock(mutex_);
  status_.state = state;
  status_.error_code = error_code;
  status_.message = message;
}

AudioControl::Snapshot AudioControl::snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return status_;
}

void HostAudioControl::RequestMute(bool muted) {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_ = true;
  pending_muted_ = muted;
}

bool HostAudioControl::TakePending(protocol::HostAudio* out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!pending_) {
    return false;
  }
  pending_ = false;
  awaiting_reply_ = true;
  if (out != nullptr) {
    out->action = pending_muted_ ? protocol::HostAudioAction::Mute
                                 : protocol::HostAudioAction::Unmute;
    out->seq = next_seq_++;
  }
  return true;
}

void HostAudioControl::MarkPending() {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_ = true;
}

void HostAudioControl::OnState(const protocol::HostAudioState& state) {
  std::lock_guard<std::mutex> lock(mutex_);
  // 回包到了（无论成功、不支持还是失败）：这一条请求不再"在等"。
  awaiting_reply_ = false;
  state_.have_state = true;
  state_.ok = state.ok;
  state_.muted = state.muted;
  state_.error_code = state.error_code;
  state_.message = state.message;
}

bool HostAudioControl::HasAwaitingReply() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return awaiting_reply_;
}

HostAudioControl::Snapshot HostAudioControl::snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return state_;
}

AudioClient::AudioClient(media::AudioPlaybackBackend* backend) : backend_(backend) {}

void AudioClient::OnState(const protocol::AudioState& state) {
  switch (state.state) {
    case protocol::AudioStreamState::Streaming:
      (void)StartPlayback(state);
      return;
    case protocol::AudioStreamState::Stopped:
    case protocol::AudioStreamState::Denied:
    case protocol::AudioStreamState::Error:
      // 拒绝/错误/停止都要释放设备：被拒绝之后还占着播放设备，是"用户以为关了其实没关"
      // 的那一类事故（与摄像头那条同一条纪律）。
      if (playing_ && backend_ != nullptr) {
        backend_->Stop();
      }
      playing_ = false;
      // 本端播放错误只属于"上一次起播"：对端已经回了停止/拒绝/错误，再留着它会把
      // 之后每一条 Stopped 都盖成 Error（audio_stop 后状态永远回不到 OFF）。
      last_error_code_.clear();
      last_error_message_.clear();
      return;
    case protocol::AudioStreamState::Starting:
      return;  // 只是"请求已受理"，真正能播要等 Streaming 带回 ASC
  }
}

bool AudioClient::Poll() {
  if (!playing_ || backend_ == nullptr || !backend_->DeviceLost()) {
    return false;
  }
  // 设备没了：先把后端收干净（它自己可能已经停了渲染线程），再如实报 AUDIO_NO_DEVICE。
  // 不清 playing_ 的话，下一次 Streaming 会被"已在播"挡住，用户只能重启会话。
  backend_->Stop();
  Fail(media::AudioPlaybackOutcome::NoDevice, "playback device was lost while streaming");
  return true;
}

bool AudioClient::StartPlayback(const protocol::AudioState& state) {
  if (backend_ == nullptr) {
    // 本平台没有播放实现（Linux 桌面壳）：如实说"本端不支持"，而不是静默无声。
    Fail(media::AudioPlaybackOutcome::Unsupported, "this build has no audio playback backend");
    return false;
  }
  if (playing_) {
    return true;  // 已在播：重复的 streaming 状态不改配置（切换设备会先来一条 stopped）
  }
  if (state.asc.empty()) {
    // 没有 ASC 就建不起解码器。这不是"晚点再说"：主控端收到 streaming 却拿不到配置，
    // 说明对端实现有缺口，必须报出来（否则用户听到的是永久静音）。
    Fail(media::AudioPlaybackOutcome::Failed, "audio_state has no AudioSpecificConfig");
    return false;
  }
  media::AudioPlaybackConfig config{};
  config.sample_rate = state.sample_rate;
  config.channels = state.channels;
  config.asc = state.asc;
  std::string detail;
  const media::AudioPlaybackOutcome outcome = backend_->Start(config, &detail);
  if (outcome != media::AudioPlaybackOutcome::Started) {
    Fail(outcome, detail);
    return false;
  }
  playing_ = true;
  last_error_code_.clear();
  last_error_message_.clear();
  return true;
}

void AudioClient::Fail(media::AudioPlaybackOutcome outcome, const std::string& detail) {
  playing_ = false;
  switch (outcome) {
    case media::AudioPlaybackOutcome::NoDevice:
      last_error_code_ = CodeName(protocol::ErrorCode::AudioNoDevice);
      break;
    case media::AudioPlaybackOutcome::Busy:
      last_error_code_ = CodeName(protocol::ErrorCode::AudioBusy);
      break;
    case media::AudioPlaybackOutcome::Unsupported:
      last_error_code_ = CodeName(protocol::ErrorCode::CapabilityUnsupported);
      break;
    case media::AudioPlaybackOutcome::Failed:
    case media::AudioPlaybackOutcome::Started:
      last_error_code_ = CodeName(protocol::ErrorCode::Internal);
      break;
  }
  last_error_message_ = detail;
}

void AudioClient::OnFrame(std::uint64_t seq, const std::uint8_t* data, std::size_t size,
                          std::uint16_t duration_ms) {
  if (!playing_ || backend_ == nullptr || data == nullptr || size == 0) {
    return;
  }
  backend_->Submit(seq, data, size, duration_ms);
}

void AudioClient::Shutdown() {
  if (backend_ != nullptr) {
    backend_->Stop();
  }
  playing_ = false;
}

media::AudioPlaybackStats AudioClient::stats() const {
  if (backend_ == nullptr) {
    return media::AudioPlaybackStats{};
  }
  return backend_->Stats();
}

}  // namespace session
}  // namespace nycdesk
