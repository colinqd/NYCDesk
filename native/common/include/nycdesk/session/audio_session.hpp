// 麦克风会话状态机（schema_rev 24）：同意判定 + 设备表 + 起停 + 设备消失的如实上报。
//
// 为什么单独一层，而不是把逻辑写进 host_runner：与摄像头同一条理由 —— 同意判定（默认拒绝）
// 与状态迁移是可离线验证的纯逻辑，放进那个 1800 行的会话循环里就只能靠端到端猜；
// 平台层（win_media）只做 OS 调用，协议错误码与状态名不该出现在那里。
//
// 状态机（合法迁移只有这些，其余一律回到当前状态并如实回报）：
//   Stopped --start(允许)--> Starting --> Streaming
//   Stopped --start(未授权)--> Denied      （终态：重试同一请求不会成功）
//   Stopped --start(无设备)--> Error{no_device}
//   Stopped --start(被占用)--> Error{busy}
//   Streaming --stop--> Stopped           （设备句柄立即释放）
//   Streaming --设备消失--> Error{no_device}（终态：不许自动重开，也不许发静音）
//   Streaming --start(另一台)--> Starting --> Streaming （旧设备先 Stop）
//
// 与摄像头的一处**刻意不同**：音频没有带宽降档（NoteCongestion/NoteRecovered）。
//   * 音频是 64 kbps 的常量流，降一档只会让语音更糊，不能省出有意义的带宽；
//   * 拥塞时要丢的是**一帧**（21 ms），而不是降分辨率 —— 丢帧必须由发送侧记账，
//     不许在这里悄悄变成「降质量」然后让用户以为链路没问题。

#ifndef NYCDESK_SESSION_AUDIO_SESSION_HPP_
#define NYCDESK_SESSION_AUDIO_SESSION_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/errors_gen.hpp"
#include "nycdesk/media/audio.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

// 媒体层的类型在本层高频出现；用 using 而不是到处写 media::（与 CameraSession 同）。
using media::AudioCaptureBackend;
using media::AudioDeviceInfo;
using media::AudioStartOutcome;
using media::PcmBlock;

struct AudioSessionConfig {
  // 被控端是否已显式授权（--allow-audio）。false = 一切请求回 denied，且不枚举设备。
  bool allowed{false};
  // 平台后端（可空）。空 = 本平台没有麦克风实现（例如 Linux 当前的构建）。
  AudioCaptureBackend* backend{nullptr};
};

class AudioSession {
 public:
  explicit AudioSession(AudioSessionConfig config);

  AudioSession(const AudioSession&) = delete;
  AudioSession& operator=(const AudioSession&) = delete;

  bool allowed() const noexcept { return config_.allowed; }
  bool streaming() const noexcept { return state_ == protocol::AudioStreamState::Streaming; }
  protocol::AudioStreamState state() const noexcept { return state_; }
  const std::string& active_audio_id() const noexcept { return active_audio_id_; }

  // 设备表。未授权时**不碰后端**并返回空表（设备表本身就是隐私：这台机器有没有麦克风）。
  Status ListDevices(std::vector<AudioDeviceInfo>* out) const;

  // audio_start 的处理结果（含拒绝与错误），调用方原样发 audio_state。
  // 注意：返回的 state 里**没有 ASC**（本层不持有编码器）；调用方建好编码器后自行填上
  // 再发 —— 否则主控端收到 streaming 却建不起解码器。
  protocol::AudioState Start(const protocol::AudioStart& request);
  // audio_stop：设备立即释放（隐私设备不能留在后台采着）。
  protocol::AudioState Stop(const std::string& reason);

  // 取一块 PCM：没在推流返回 NotFound（不是错误）。
  Status Acquire(PcmBlock* block);

  // 设备在推流中消失：转 Error{AUDIO_NO_DEVICE}、停后端、返回 true（**只报一次**）。
  // 返回 false = 没有这件事；out 仅在 true 时被写。
  // 为什么不是「Acquire 一直返回 NotFound」：那与「这一拍照还没到」不可区分，宿主会一直
  // 等下去，而主控端只看到「没声音」—— 这正是「不许静默发静音」的另一面。
  bool TakeDeviceLost(protocol::AudioState* out);

  // 跟随默认设备时系统默认变了（PR-2 复核 medium 1）：停旧开新，返回 true（**只报一次**）。
  // out 是新状态（Streaming 或 Error{no_device}）；显式 id 不跟随默认，恒 false。
  bool TakeDefaultChanged(protocol::AudioState* out);

  // 会话结束/断开：停流并释放设备（幂等）。
  void Shutdown();

  std::uint16_t sample_rate() const noexcept { return sample_rate_; }
  std::uint8_t channels() const noexcept { return channels_; }
  std::uint32_t kbps() const noexcept { return kbps_; }

 private:
  protocol::AudioState MakeState(protocol::AudioStreamState state, protocol::ErrorCode error,
                                 std::string message) const;
  protocol::AudioState BeginCapture(const AudioDeviceInfo& device, media::AudioEndpoint endpoint,
                                    bool follow_default);
  void ResetToStopped();

  AudioSessionConfig config_;
  protocol::AudioStreamState state_{protocol::AudioStreamState::Stopped};
  std::string active_audio_id_;
  // 在推的设备属于哪类端点（PR-2，NYCD-433）：「听麦克风 ↔ 听扬声器」的切换判据，
  // 只比 id 不够——空 id 表示"该类型默认"，类型变了必须先停再开。
  media::AudioEndpoint active_endpoint_{media::AudioEndpoint::Capture};
  // 当前这一路是不是「跟随该类型默认设备」（请求时 audio_id 为空）。默认变化时只有
  // 这一路要停旧开新；显式 id 是用户的固定选择，不许被系统默认变化悄悄改掉。
  bool following_default_{false};
  // 上一次失败的错误码（枚举，不是字符串）：字符串只在生成 AudioState 时拼一次。
  protocol::ErrorCode last_error_{protocol::ErrorCode::Internal};
  std::uint16_t sample_rate_{media::kAudioSampleRate};
  std::uint8_t channels_{media::kAudioChannels};
  std::uint32_t kbps_{media::kAudioDefaultKbps};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_AUDIO_SESSION_HPP_
