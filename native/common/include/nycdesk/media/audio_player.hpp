// 主控端播放后端接口（schema_rev 29，COL-255）：AAC-LC 解码 + 本机扬声器输出。
//
// 分层与 AudioCaptureBackend 完全对称：
//   * 接口与「结果分类」在 common（会话层据此翻译成协议错误码）；
//   * 平台实现各一份：Windows 是 Media Foundation 的 AAC 解码 MFT + WASAPI 共享模式
//     （native/win_media/audio_player_win.cpp），Linux 本版没有实现（如实 NotSupported）。
// 为什么解码不用第三方库：本轮明确不许引 ffmpeg；而「播放被控端麦克风」必须解 AAC-LC，
// Windows 自带的 MF AAC Decoder 就是唯一不用新增依赖的来源（与编码侧同一套口径）。
//
// 为什么接口里没有"音量"：本功能的音量归被控端（那边采集增益已调过，见 COL-230），
// 主控端放大只会把量化噪声一起放大。播放端只做「解码 + 按节拍交 PCM」。
//
// 线程语义：Start / Submit / Stop 都在**会话线程**调用；实现内部的 WASAPI 渲染线程
// 自己跑，Submit 只做解码 + 塞进抖动缓冲（临界区只有一次 deque 操作），不阻塞会话。

#ifndef NYCDESK_MEDIA_AUDIO_PLAYER_HPP_
#define NYCDESK_MEDIA_AUDIO_PLAYER_HPP_

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace media {

// 打开播放设备的结论分类（不是错误字符串）：会话层按类翻译成 AUDIO_NO_DEVICE / AUDIO_BUSY。
// NoDevice 与 Busy 必须分开 —— 一个该换设备，一个该关掉占用的程序再试一次。
enum class AudioPlaybackOutcome : std::uint8_t {
  Started = 0,
  NoDevice = 1,
  Busy = 2,
  Failed = 3,
  Unsupported = 4,
};

// 名字只用于日志（平台后端与用例都读它）。内联：它没有状态，单独一个 .cpp 只会让
// 两个平台工程各自多一条链接边。
inline const char* AudioPlaybackOutcomeName(AudioPlaybackOutcome outcome) noexcept {
  switch (outcome) {
    case AudioPlaybackOutcome::Started:
      return "Started";
    case AudioPlaybackOutcome::NoDevice:
      return "NoDevice";
    case AudioPlaybackOutcome::Busy:
      return "Busy";
    case AudioPlaybackOutcome::Failed:
      return "Failed";
    case AudioPlaybackOutcome::Unsupported:
      return "Unsupported";
  }
  return "Unknown";
}

// 起播需要的参数：来自被控端的 audio_state（48 kHz AAC-LC，单声道或立体声 + ASC）。
struct AudioPlaybackConfig {
  std::uint32_t sample_rate{48000};
  std::uint8_t channels{1};
  // AAC AudioSpecificConfig（Android 的 csd-0）。MF 解码器靠它建输出类型；空 = 不能起播。
  std::vector<std::uint8_t> asc;
};

// 播放侧的观测账：UI/日志用它回答「有没有声音、丢了多少、卡在哪」。
struct AudioPlaybackStats {
  std::uint32_t jitter_ms{0};
  std::uint64_t submitted_frames{0};
  std::uint64_t decoded_frames{0};
  std::uint64_t played_frames{0};
  std::uint64_t silence_samples{0};
  std::uint64_t late_dropped{0};
  std::uint64_t overflow_dropped{0};
  std::uint64_t decode_errors{0};
};

// 收工时的一行账（与 camera_rx / audio_state 同一条可观测纪律）：没提交过帧就不打，
// 免得每次关开关都刷一行全零。格式只此一份，平台层只调这一句。
inline void PrintAudioPlaybackStats(const AudioPlaybackStats& stats) {
  if (stats.submitted_frames == 0) {
    return;
  }
  std::printf(
      "audio_playout stats submitted=%llu decoded=%llu played=%llu decode_errors=%llu "
      "jitter_ms=%u late_dropped=%llu overflow_dropped=%llu\n",
      static_cast<unsigned long long>(stats.submitted_frames),
      static_cast<unsigned long long>(stats.decoded_frames),
      static_cast<unsigned long long>(stats.played_frames),
      static_cast<unsigned long long>(stats.decode_errors),
      static_cast<unsigned>(stats.jitter_ms),
      static_cast<unsigned long long>(stats.late_dropped),
      static_cast<unsigned long long>(stats.overflow_dropped));
  std::fflush(stdout);
}

class AudioPlaybackBackend {
 public:
  virtual ~AudioPlaybackBackend() = default;

  // 打开解码器与播放设备。detail 回填人类可读原因（失败时给 UI 的气泡用）。
  // 参数不合法（asc 为空 / 声道不是 1 或 2）返回 Failed 且 detail 说明原因。
  virtual AudioPlaybackOutcome Start(const AudioPlaybackConfig& config, std::string* detail) = 0;

  // 一帧 AAC（raw，无 ADTS）。内部解码并推进抖动缓冲。失败只计数，不改会话状态 ——
  // 一帧坏数据不该让整条会话断掉（下一帧通常就好了）。
  virtual void Submit(std::uint64_t seq, const std::uint8_t* data, std::size_t size,
                      std::uint16_t duration_ms) = 0;

  // 停流并释放设备（幂等）。切换设备时先 Stop 再 Start。
  virtual void Stop() = 0;

  virtual AudioPlaybackStats Stats() const = 0;

  // 播放设备在**播的过程中**没了（拔耳机、切走默认设备、独占被抢）？
  //
  // 为什么必须问、不能靠 Submit 的失败来发现：设备没了之后一帧数据都没有，Submit 根本
  // 不会被调用 —— 只靠返回值的话，界面会一直显示"正在播放"，而且再点一次也起不来。
  // 会话层每一拍问一次，拿到 true 就停后端并如实报 AUDIO_NO_DEVICE。
  virtual bool DeviceLost() const = 0;
};

// 平台工厂（每个平台一份实现，链接期必须都有定义）。
// Windows：Ok + 后端（默认播放设备）。
// Linux：NotSupported + nullptr（本版未实现）——不能返回 Ok + nullptr：
//   那会被读成"有音频子系统但没有设备"，而这里真正的意思是"这一层还没有"。
Status CreateAudioPlaybackBackend(AudioPlaybackBackend** out);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_AUDIO_PLAYER_HPP_
