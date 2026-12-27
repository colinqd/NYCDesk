// 主控端音频（schema_rev 29，COL-255）：起停请求队列 + 播放状态机 + 设备错误翻译。
//
// 为什么请求走队列而不是"直接发一条 audio_start"：FFI 的入口是**线程安全**的 C 接口，
// 而协议发送只能在会话线程上碰通道。与 CameraControl / DisplayTarget 同形：UI 线程
// 登记请求，会话线程每拍取一次、发不出去就挂回去下一拍重发。
//
// 为什么播放状态机在 common：audio_state → 后端起停 → 失败翻成哪个错误码，这三件事
// 与操作系统无关，而 Android 主控端已经有一份等价逻辑（MediaSwitch）。放进平台层之后
// 「音频被拒绝」与「本机没有播放设备」在两个壳里会给出不同的错误码 —— 用户看到的文案
// 就会不一致，而这就是本轮任务要消灭的那类分叉。

#ifndef NYCDESK_SESSION_AUDIO_CLIENT_HPP_
#define NYCDESK_SESSION_AUDIO_CLIENT_HPP_

#include <cstdint>
#include <mutex>
#include <string>

#include "nycdesk/media/audio_player.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

// 起停请求（主控端按钮 → 会话线程）。
struct AudioRequest {
  bool start{false};
  std::string audio_id;  // 空 = 让被控端用系统默认设备（按 source 的类型）
  std::uint32_t kbps{0};  // 0 = 用协议默认（被控端夹到 32..128）
  // 采哪类源（schema_rev 36，PR-2）：0 = 麦克风（既有）；1 = 扬声器 loopback。
  // 与 protocol::AudioSource 的 wire 值一致——UI 传 0/1，会话层翻译成枚举。
  int source{0};
};

// 被控端麦克风这一路的开关（audio_start / audio_stop）。
class AudioControl {
 public:
  void RequestStart(const AudioRequest& request);
  void RequestStop();
  bool TakePending(AudioRequest* out);
  // 这条请求没发出去（通道忙）：重新挂起，下一拍照最新值重发。
  void MarkPending();

  // 会话线程：把对端 audio_state 的结论记下来（UI 读它画按钮与原因气泡）。
  void SetStatus(protocol::AudioStreamState state, const std::string& error_code,
                 const std::string& message);

  struct Snapshot {
    protocol::AudioStreamState state{protocol::AudioStreamState::Stopped};
    std::string error_code;
    std::string message;
  };
  Snapshot snapshot() const;

 private:
  mutable std::mutex mutex_;
  AudioRequest request_{};
  bool pending_{false};
  Snapshot status_{};
};

// 被控端外放静音（host_audio / host_audio_state）。
//
// 为什么按钮状态必须来自这里而不是"我点过什么"：静音是**被控端设备**的状态，主控端只有
// 请求权。做乐观置灰之后一次失败就让按钮长期显示反了，而用户只能靠听来发现。
class HostAudioControl {
 public:
  // seq 由本对象自增：FFI 线程与会话线程都会读它，用外部传入的序号会在并发下重号。
  void RequestMute(bool muted);
  bool TakePending(protocol::HostAudio* out);
  void MarkPending();
  // 会话线程：收到 host_audio_state（对回包或初值都算）。
  void OnState(const protocol::HostAudioState& state);
  // 有一条请求已经发出去、还在等回包。会话层据此把「老被控端回的 VERSION_UNSUPPORTED」
  // 翻成本功能的结论（否则按钮永远停在"等待被控端…"）。
  bool HasAwaitingReply() const;

  struct Snapshot {
    bool have_state{false};  // false = 还没收到过被控端的真实状态
    bool ok{false};
    bool muted{false};
    std::string error_code;
    std::string message;
  };
  Snapshot snapshot() const;

 private:
  mutable std::mutex mutex_;
  bool pending_{false};
  bool awaiting_reply_{false};
  bool pending_muted_{false};
  std::uint32_t next_seq_{1};
  Snapshot state_{};
};

// 播放侧状态机：audio_state → 后端起停；媒体帧（stream 3）→ 解码 + 抖动缓冲。
class AudioClient {
 public:
  explicit AudioClient(media::AudioPlaybackBackend* backend);

  // 收到 audio_state：Streaming 才开始播放（Starting 只是"请求已受理"），
  // Stopped/Denied/Error 都要停后端并释放设备 —— 拒绝也要走这里，否则设备会一直开着。
  void OnState(const protocol::AudioState& state);

  void OnFrame(std::uint64_t seq, const std::uint8_t* data, std::size_t size,
               std::uint16_t duration_ms);

  void Shutdown();

  // 会话线程每拍问一次：播放中设备被拔掉/切走时，渲染线程只会停，不会自己发消息。
  // 返回 true = 这一拍刚刚发现设备没了（后端已停、playing_ 已清、错误码已置）。
  bool Poll();

  bool playing() const { return playing_; }
  // 播放设备打不开时的错误码（AUDIO_NO_DEVICE / AUDIO_BUSY）与原因；空 = 没出错。
  const std::string& last_error_code() const { return last_error_code_; }
  const std::string& last_error_message() const { return last_error_message_; }
  media::AudioPlaybackStats stats() const;

 private:
  bool StartPlayback(const protocol::AudioState& state);
  void Fail(media::AudioPlaybackOutcome outcome, const std::string& detail);

  media::AudioPlaybackBackend* backend_{nullptr};
  bool playing_{false};
  std::string last_error_code_;
  std::string last_error_message_;
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_AUDIO_CLIENT_HPP_
