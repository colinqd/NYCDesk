// 麦克风采集接口（schema_rev 24，被控端 → 主控端第三路流）。
//
// 分层纪律与 CaptureBackend / CameraBackend 完全一致：接口在 common，平台实现各一份
// （Windows：native/win_media/audio_wasapi.cpp，WASAPI 共享模式）。
//
// 为什么麦克风不复用摄像头那条接口：摄像头的语义是「一台设备的帧流」（格式表、BGRA 帧、
// 独占），麦克风的语义是「一路等间隔的 PCM 块」（采样率、块大小、PCM 格式）。硬塞进去
// 会让每个实现都要回答一半与自己无关的问题，而「拿不到数据就交一帧静音」这种最坏错法
// 正是从这种含糊里长出来的 —— 见下面对 device_lost 的约定。
//
// 显式同意：本接口**不**负责同意判定。是否允许由会话层持有（HostConfig.allow_audio，
// 默认拒绝），未授权时连 Enumerate 都不会被调用 —— 设备表本身就是隐私。
//
// 输出格式固定为 **48 kHz / 16 bit / 立体声 PCM**（小端、交错排列、每声道一个 int16）。
// 为什么固定而不是沿用设备混音格式：编码器（AAC-LC）的输入必须是确定的；让上层为
// 44.1k/单声道/浮点各写一条转换，等于把「同一个功能有 N 条路径」再复制一遍。WASAPI 的
// AUTOCONVERTPCM 会把 48k/16bit/立体声这一份格式转换交给音频引擎，平台层不做重采样。

#ifndef NYCDESK_MEDIA_AUDIO_HPP_
#define NYCDESK_MEDIA_AUDIO_HPP_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace media {

// 采集口径：三项都是**产品约定**，不是设备能力（设备不支持时由平台层的格式转换兜住）。
inline constexpr std::uint16_t kAudioSampleRate = 48000;
// 立体声（2026-12-15 第二次调整）：用户实测 96 kbps 单声道「明显清晰很多，但男声低音稍差」。
// 单声道是把 L/R 直接相加下混，左右反相的贝斯/低音会互相抵消——这正好解释「低音变薄」。
// 改为 2 声道后由 WASAPI 的 AUTOCONVERTPCM 上混（设备是单声道时它照样兜住），
// 播放侧（Android `AudioPlayer`、桌面 client）本来就按解码出的 `channels` 选 MONO/STEREO。
inline constexpr std::uint8_t kAudioChannels = 2;
// 10 ms 一块：宿主每拍（约 5–10 ms）取一次，一块正好是「一拍到两拍」的量。再大意味着
// 端到端延迟的下限跟着变大，再小则系统调用占比变高、抖动被放大。
inline constexpr std::uint16_t kAudioBlockMs = 10;
inline constexpr std::uint32_t kAudioBlockFrames =
    static_cast<std::uint32_t>(kAudioSampleRate) * kAudioBlockMs / 1000u;

// 码率口径（kbps）。放在这一层而不是编码器头里：会话层要在**建编码器之前**就把请求夹到
// 区间内并回报 audio_state，而它只依赖本头（不依赖任何编码器实现）。
// 默认 128（立体声 48 kHz 下，64 kbps 对音乐类内容明显发闷）；下限 96（Windows 的
// AAC MFT 在立体声下拒绝低于 96 kbps 的输出类型，实测 `SetOutputType hr=0xC00D36B4`，
// 整条音频随之报「no AAC encoder」）；上限 192（再高对 AAC-LC 立体声的语音/音乐混合
// 内容感知收益很小，却会和视频抢通道）。夹取规则只此一份：三端必须给出同一个答案。
inline constexpr std::uint32_t kAudioDefaultKbps = 128;
inline constexpr std::uint32_t kAudioMinKbps = 96;
inline constexpr std::uint32_t kAudioMaxKbps = 192;

inline std::uint32_t ClampAudioKbps(std::uint32_t kbps) {
  if (kbps == 0) {
    return kAudioDefaultKbps;
  }
  if (kbps < kAudioMinKbps) {
    return kAudioMinKbps;
  }
  if (kbps > kAudioMaxKbps) {
    return kAudioMaxKbps;
  }
  return kbps;
}

// 设备端点类型（schema_rev 36 的 AudioEndpoint 词表的媒体层原像；平台层不认识协议枚举，
// 会话层负责翻译）。Capture = 麦克风类采集端点；Render = 扬声器类端点 —— 对 Render 端点
// 起采集就是 WASAPI loopback（把被控端正在播放的声音采回来转发，NYCD-433 任务 B PR-2）。
enum class AudioEndpoint : std::uint8_t {
  Capture = 0,
  Render = 1,
};

struct AudioDeviceInfo {
  // 设备稳定标识：Windows 上是设备符号链接的摘要（插拔顺序变了也不变）。
  // 它不是数组下标 —— 主控端会把它记进设置，下标会随枚举顺序漂移。
  std::string audio_id;
  std::string name;
  // 系统默认采集设备。单独一位而不是「排在第一个」：默认设备会随用户插拔耳机而变，
  // 枚举顺序不会。Render 设备按「该类型的默认」标记（is_default 语义 = 本类型默认）。
  bool is_default{false};
  // 这台设备挂在哪类端点上。麦克风表（rev 35 及更早对端）全部是 Capture。
  AudioEndpoint endpoint{AudioEndpoint::Capture};
};

// 一次起流请求（来自 session.audio_start 的期望值；平台层负责夹到本接口的口径内）。
struct AudioCaptureRequest {
  std::string audio_id;  // 空 = 该类型的系统默认设备
  std::uint16_t sample_rate{kAudioSampleRate};
  std::uint8_t channels{kAudioChannels};
  // 采哪类端点：Capture = 麦克风；Render = 扬声器 loopback（WASAPI
  // AUDCLNT_STREAMFLAGS_LOOPBACK）。设备 id 指向的类型必须与此一致，由会话层校验。
  AudioEndpoint endpoint{AudioEndpoint::Capture};
  // 空 id 请求 = 跟随该类型的系统默认设备（PR-2 复核 medium 1）。会话层把解析出的
  // 具体 id 填进 audio_id 供回报，同时用这一位告诉平台层「默认变了要跟着换」——
  // 只传具体 id 会让后端丢失「跟随默认」语义，Windows 切默认扬声器后继续采旧端点。
  bool follow_default{false};
};

// 起流结果的**分类**，不是错误字符串：会话层要按类翻译成 AUDIO_* 错误码，
// 平台层不该知道协议里有哪些码。Denied 只在「系统隐私设置禁止访问麦克风」时由平台层
// 给出，与被控端的 --allow-audio 是两件事：后者在设备被打开之前就已判定，到不了这里。
enum class AudioStartOutcome : std::uint8_t {
  Started = 0,
  NoDevice = 1,
  Busy = 2,
  Denied = 3,
  Failed = 4,
};

// 后端 Start 的统一前置：三个出参必须有效，且 *outcome 先置 Failed（调用方据此区分
// "没有结果"与"有结果但没起"）。两个实现（WASAPI / 合成）共用 —— 判据只留一份，
// 否则某天只在一个实现里补上空指针检查，就是两个后端行为不一致的开头。
// Linux 占位直接返回 NotSupported，不经过这里。
inline bool BeginAudioStart(std::uint16_t* sample_rate, std::uint8_t* channels,
                            AudioStartOutcome* outcome) {
  if (sample_rate == nullptr || channels == nullptr || outcome == nullptr) {
    return false;
  }
  *outcome = AudioStartOutcome::Failed;
  return true;
}

// 一块 PCM。data 指向后端内部缓冲（或后端的环形缓冲里的连续段），只在下一次 Acquire 之前
// 有效；frames 是**采样帧数**（单声道下等于样本数），不是字节数。
struct PcmBlock {
  const std::int16_t* data{nullptr};
  std::uint32_t frames{0};
  std::uint64_t timestamp_us{0};
};

class AudioCaptureBackend {
 public:
  virtual ~AudioCaptureBackend() = default;

  // 枚举设备。没有设备是 **Ok + 空表**，不是错误：主控端要能区分「这台机器没有麦克风」
  // （换一台机器）与「枚举失败」（看日志）。
  virtual Status Enumerate(std::vector<AudioDeviceInfo>* out) = 0;

  // 打开设备并开始出数据。成功时 actual 回填实际采样率/声道（夹过之后的），上层据此回报
  // audio_state —— 不许拿请求值冒充实际值。
  virtual Status Start(const AudioCaptureRequest& request, std::uint16_t* actual_sample_rate,
                       std::uint8_t* actual_channels, AudioStartOutcome* outcome) = 0;

  // 取一块 PCM。非阻塞：这一拍没有新数据返回 Status::NotFound（不是错误）。
  virtual Status Acquire(PcmBlock* out) = 0;

  // 推流中设备消失（拔掉 / 驱动重置 / 被禁用）：返回 true **一次**（读到即可清零）。
  //
  // 为什么必须单列一个信号、而不是「Acquire 一直 NotFound」：一直没数据与设备没了在
  // 用户那里的处置完全不同（等一下 vs 换设备/插回去），而宿主**不许**用「持续交静音」
  // 把第二种演成第一种 —— 主控端会以为对端在安静地说话，实际上麦克风早没了。
  virtual bool TakeDeviceLost() = 0;

  // 跟随默认设备（request.follow_default）时系统默认变了：返回 true **一次**。
  // 会话层据此停旧开新；显式 id 不跟随默认，恒 false。默认实现给不跟随的后端用
  // （合成后端 / Linux 占位），它们不需要改任何一行。
  virtual bool TakeDefaultChanged() { return false; }

  // 关闭设备并立即释放句柄（幂等）。断开连接/关开关都必须走它：麦克风是隐私设备，
  // 留在后台采着等于用户不知道自己在被录音。
  virtual Status Stop() = 0;
  virtual bool running() const = 0;
};

// 平台实现入口。**两个平台都必须给一份**：native/host/main.cpp 无条件调用它，
// 少一个平台就是链接期 undefined reference（不是运行期降级）。
//   * Windows：native/win_media/audio_wasapi.cpp（WASAPI 共享模式 + AUTOCONVERTPCM）；
//   * Linux  ：native/linux_media/audio_backend_linux.cpp（PulseAudio/PipeWire 未接，如实 NotSupported）。
// 没有可用麦克风时返回 Ok + nullptr，由调用方决定要不要把「本机没有麦克风」报给主控端；
// **平台根本没实现**这一层能力时返回 NotSupported —— 两者语义不同，别拿空表混过去。
Status CreateAudioCaptureBackend(AudioCaptureBackend** out);

// 合成麦克风（common 内实现，native/common/src/media/audio_synthetic.cpp）。
//
// 与合成摄像头同一条理由：没有麦克风的机器（CI、服务器、临时机器）也要能端到端验证
// 「第三路流」这条链。它**只在宿主显式 --audio-synthetic 时**被创建，且与真实设备共用
// 同一份接口与同一条「默认拒绝」路径 —— 不是绕过产品逻辑的后门，而是一台没有麦克风的机器。
// 内容按时间变化（正弦 + 计数，不是静音），「有没有真的在出数据」才看得见。
Status CreateSyntheticAudioCaptureBackend(AudioCaptureBackend** out);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_AUDIO_HPP_
