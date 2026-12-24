// Windows 主控端播放：Media Foundation 解 AAC-LC → WASAPI 共享模式外放（schema_rev 29，COL-255）。
//
// 为什么是 MF 解码 + WASAPI 输出：
//   * 本轮明确不许引第三方依赖（ffmpeg 不在允许清单里）；Windows 自带的 AAC Decoder MFT
//     是唯一不用新增依赖就能解 AAC-LC 的来源，而且与编码侧（audio_encoder_mf.cpp）同一套
//     类型口径（48 kHz / 16 bit / 单声道或立体声 / raw AAC + ASC）；
//   * 输出走 WASAPI **共享**模式：主控端往往正在开会/听歌，独占模式会把用户自己的程序踢掉。
//
// 为什么解码在这里做、抖动缓冲在 common：解码是 OS 能力（MFT），排程是产品口径（水位、
// 丢最旧、补静音），而 Android 主控端已经有一份等价排程。平台层只该出现前者。
//
// 线程模型：
//   * Submit 在**会话线程**：ProcessInput/ProcessOutput 同步解一帧（AAC-LC 1024 样本，
//     微秒级），把 PCM 推进抖动缓冲；
//   * 渲染线程由本文件自己起：等 WASAPI 的事件 → 取一块 → 从抖动缓冲 Pull（不足补静音）
//     → ReleaseBuffer。会话线程从不等待播放设备。
//
// 失败分类（交给会话层翻译成 AUDIO_NO_DEVICE / AUDIO_BUSY）：
//   * 没有默认播放设备 / 设备被拔掉 → NoDevice；
//   * AUDCLNT_E_DEVICE_IN_USE / AUDCLNT_E_EXCLUSIVE_MODE_ONLY → Busy；
//   * 解码器建不起来（MF 缺 AAC 解码器）→ Failed。
//
// 平台层边界：本文件只调 OS API，不出现协议枚举 / 错误码字符串。

#include "mf_common.hpp"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mftransform.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

#include "nycdesk/media/audio_encoder.hpp"
#include "nycdesk/media/audio_jitter.hpp"
#include "nycdesk/media/audio_player.hpp"

namespace nycdesk {
namespace media {
namespace {

using mf_detail::ComPtr;
using mf_detail::EnsureCom;
using mf_detail::AcquireMf;
using mf_detail::ReleaseMf;
using mf_detail::FromHr;
using mf_detail::NoteHr;

// 渲染端引擎缓冲 100 ms（与采集侧同一数字）：足够吸收一次调度抖动，又不会让"对端说话"
// 到"听到"之间多出一整段可感知的延迟。抖动缓冲（80 ms 目标）在它之上再排一次。
constexpr REFERENCE_TIME kRenderBufferDuration = 100ll * 10000ll;

Status MakePcmType(std::uint32_t rate, std::uint16_t channels, ComPtr<IMFMediaType>* out) {
  ComPtr<IMFMediaType> type;
  HRESULT hr = ::MFCreateMediaType(type.GetAddressOf());
  if (FAILED(hr)) {
    return FromHr(hr);
  }
  hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
  if (SUCCEEDED(hr)) {
    hr = type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, channels * 2u);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * channels * 2u);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, 1);
  }
  if (FAILED(hr)) {
    return FromHr(hr);
  }
  *out = type;
  return Status::Ok;
}

Status MakeAacInputType(std::uint32_t rate, std::uint16_t channels,
                        const std::vector<std::uint8_t>& asc, ComPtr<IMFMediaType>* out) {
  ComPtr<IMFMediaType> type;
  HRESULT hr = ::MFCreateMediaType(type.GetAddressOf());
  if (FAILED(hr)) {
    return FromHr(hr);
  }
  hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
  if (SUCCEEDED(hr)) {
    hr = type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels);
  }
  // payload type 0 = raw AAC（不带 ADTS 头）：被控端发来的就是 raw 帧 + 独立 ASC。
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
  }
  // MF_MT_USER_DATA 对 MFAudioFormat_AAC 是「HEAACWAVEINFO 去掉 WAVEFORMATEX 的 12 字节 + ASC」；
  // 只塞 ASC 时 SetInputType 直接拒（实测 "AAC decoder rejected the input format"）。
  if (SUCCEEDED(hr) && !asc.empty()) {
    const std::vector<std::uint8_t> blob = media::BuildAacLcUserData(asc);
    hr = type->SetBlob(MF_MT_USER_DATA, blob.data(), static_cast<UINT32>(blob.size()));
  }
  if (FAILED(hr)) {
    return FromHr(hr);
  }
  *out = type;
  return Status::Ok;
}

class WasapiAacPlayer final : public AudioPlaybackBackend {
 public:
  WasapiAacPlayer() = default;
  ~WasapiAacPlayer() override { Stop(); }

  WasapiAacPlayer(const WasapiAacPlayer&) = delete;
  WasapiAacPlayer& operator=(const WasapiAacPlayer&) = delete;

  AudioPlaybackOutcome Start(const AudioPlaybackConfig& config, std::string* detail) override;
  void Submit(std::uint64_t seq, const std::uint8_t* data, std::size_t size,
              std::uint16_t duration_ms) override;
  void Stop() override;
  AudioPlaybackStats Stats() const override;

 private:
  AudioPlaybackOutcome OpenDecoder(const AudioPlaybackConfig& config, std::string* detail);
  AudioPlaybackOutcome OpenRender(std::uint32_t rate, std::uint16_t channels,
                                  std::string* detail);
  void RenderLoop();
  bool RenderOnce(std::uint32_t buffer_frames);
  void ReleaseMfOnce();
  bool DeviceLost() const override { return device_lost_.load(); }
  // 把解码器已经产出的 PCM 全部取走。返回值只表示"管线还活着"（false = 解码器坏了）。
  bool DrainOutput(std::uint64_t seq, std::uint16_t duration_ms);
  void CloseAll();

  // 解码器（会话线程独占，不需要锁）。
  ComPtr<IMFTransform> decoder_;
  ComPtr<IMFSample> output_sample_;
  ComPtr<IMFMediaBuffer> output_buffer_;
  DWORD output_capacity_{0};
  bool output_ready_{false};
  bool stream_started_{false};
  std::uint32_t out_rate_{0};
  std::uint16_t out_channels_{0};

  // 渲染端。
  ComPtr<IAudioClient> audio_client_;
  ComPtr<IAudioRenderClient> render_client_;
  HANDLE audio_event_{nullptr};
  HANDLE stop_event_{nullptr};
  std::thread render_thread_;
  std::atomic<bool> running_{false};
  // MFStartup 的引用计数与桌面/摄像头解码器**共用**（mf_detail 里那个进程级计数器）。
  // 这个标志回答"我这一份拿到了吗"：Start 在 AcquireMf 之前会先 Stop（幂等），Stop 在
  // 没拿到过的情况下也会被调（析构、AudioClient::Shutdown）—— 无条件 ReleaseMf 会吃掉
  // 别人的引用，严重时在桌面解码器还活着时 MFShutdown。
  bool mf_acquired_{false};
  // 渲染线程发现设备没了就置位；会话层每拍问一次（DeviceLost）并据此停后端、报错误。
  std::atomic<bool> device_lost_{false};

  // 抖动缓冲（解码线程 Push / 渲染线程 Pull，内部有锁）。
  AudioJitterBuffer jitter_;

  mutable std::mutex stats_mutex_;
  std::uint64_t submitted_{0};
  std::uint64_t decoded_{0};
  std::uint64_t decode_errors_{0};
  std::uint64_t played_samples_{0};
};

AudioPlaybackOutcome WasapiAacPlayer::Start(const AudioPlaybackConfig& config,
                                            std::string* detail) {
  auto fail = [detail](AudioPlaybackOutcome outcome, const char* text) {
    if (detail != nullptr) {
      *detail = text;
    }
    return outcome;
  };
  // 被控端按 kAudioChannels 发（2026-12-15 起是 2 声道立体声，之前是 1）；两种都要能播，
  // 否则用户点「打开声音」只会看到「不变量被破坏」——解码器与 WASAPI 本来就按声道数走。
  if ((config.channels != 1 && config.channels != 2) || config.sample_rate == 0) {
    return fail(AudioPlaybackOutcome::Failed, "unsupported audio format (need 48 kHz mono or stereo)");
  }
  if (config.asc.empty()) {
    return fail(AudioPlaybackOutcome::Failed, "missing AudioSpecificConfig");
  }
  Stop();  // 幂等：换设备/重开先收干净
  const Status mf = AcquireMf();
  if (!IsOk(mf)) {
    return fail(AudioPlaybackOutcome::Failed, "Media Foundation is unavailable");
  }
  mf_acquired_ = true;
  device_lost_.store(false);
  const AudioPlaybackOutcome decoder = OpenDecoder(config, detail);
  if (decoder != AudioPlaybackOutcome::Started) {
    ReleaseMfOnce();
    return decoder;
  }
  const AudioPlaybackOutcome render = OpenRender(out_rate_, out_channels_, detail);
  if (render != AudioPlaybackOutcome::Started) {
    CloseAll();
    ReleaseMfOnce();
    return render;
  }
  // 以解码器实际输出的采样率/声道数配置抖动缓冲：水位按帧数算毫秒，声道数错了会把
  // 立体声的 50 ms 当成 100 ms（提前开播、上限也提前丢帧）。
  jitter_.Configure(out_rate_, static_cast<std::uint8_t>(out_channels_));
  running_.store(true);
  render_thread_ = std::thread([this]() { RenderLoop(); });
  std::printf("audio_playout platform=windows ok=1 rate=%u channels=%u\n",
              static_cast<unsigned>(out_rate_), static_cast<unsigned>(out_channels_));
  std::fflush(stdout);
  return AudioPlaybackOutcome::Started;
}

AudioPlaybackOutcome WasapiAacPlayer::OpenDecoder(const AudioPlaybackConfig& config,
                                                  std::string* detail) {
  ComPtr<IMFTransform> transform;
  // 显式的 AAC → PCM 类型对：没有这一对时 MFTEnumEx 会把 PCM 以外的解码器也列出来。
  // 显式的 AAC → PCM 类型对 + 音频主类型：MFTEnumEx 按类型过滤，缺主类型会把视频解码器
  // 也列出来，之后的 SetInputType 会以"不支持"失败，而那个错看起来像"没有 AAC 解码器"。
  const Status activated = mf_detail::ActivateSyncTransformWithFlags(
      MFT_CATEGORY_AUDIO_DECODER, MFAudioFormat_AAC, MFAudioFormat_PCM,
      MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &transform, nullptr, nullptr,
      MFMediaType_Audio);
  if (!IsOk(activated) || transform == nullptr) {
    if (detail != nullptr) {
      *detail = "no AAC decoder MFT on this system";
    }
    return AudioPlaybackOutcome::Failed;
  }
  const Status prepared = mf_detail::ConfigureSyncTransform(transform.Get());
  if (!IsOk(prepared)) {
    if (detail != nullptr) {
      *detail = "AAC decoder cannot run in synchronous mode";
    }
    return AudioPlaybackOutcome::Failed;
  }
  ComPtr<IMFMediaType> input_type;
  Status status = MakeAacInputType(config.sample_rate, config.channels, config.asc, &input_type);
  if (!IsOk(status)) {
    return AudioPlaybackOutcome::Failed;
  }
  HRESULT hr = transform->SetInputType(0, input_type.Get(), 0);
  if (FAILED(hr)) {
    NoteHr("audio_player", "SetInputType", hr, nullptr);
    if (detail != nullptr) {
      *detail = "AAC decoder rejected the input format";
    }
    return AudioPlaybackOutcome::Failed;
  }
  ComPtr<IMFMediaType> output_type;
  status = MakePcmType(config.sample_rate, config.channels, &output_type);
  if (!IsOk(status)) {
    return AudioPlaybackOutcome::Failed;
  }
  hr = transform->SetOutputType(0, output_type.Get(), 0);
  if (FAILED(hr)) {
    NoteHr("audio_player", "SetOutputType", hr, nullptr);
    if (detail != nullptr) {
      *detail = "AAC decoder rejected the PCM output format";
    }
    return AudioPlaybackOutcome::Failed;
  }
  // 以**解码器接受后**的实际输出类型为准（它会夹声道/采样率），并据此开渲染设备。
  ComPtr<IMFMediaType> current;
  if (FAILED(transform->GetOutputCurrentType(0, current.GetAddressOf())) || current == nullptr) {
    return AudioPlaybackOutcome::Failed;
  }
  UINT32 rate = 0;
  UINT32 channels = 0;
  current->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
  current->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
  if (rate == 0 || channels == 0) {
    return AudioPlaybackOutcome::Failed;
  }
  out_rate_ = rate;
  out_channels_ = static_cast<std::uint16_t>(channels);
  transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
  transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
  stream_started_ = true;
  decoder_ = transform;
  return AudioPlaybackOutcome::Started;
}

AudioPlaybackOutcome WasapiAacPlayer::OpenRender(std::uint32_t rate, std::uint16_t channels,
                                                 std::string* detail) {
  auto fail = [detail](AudioPlaybackOutcome outcome, const char* text) {
    if (detail != nullptr) {
      *detail = text;
    }
    return outcome;
  };
  const Status com = EnsureCom();
  if (!IsOk(com)) {
    return fail(AudioPlaybackOutcome::Failed, "COM initialization failed");
  }
  ComPtr<IMMDeviceEnumerator> enumerator;
  if (!IsOk(mf_detail::CreateEndpointEnumerator(&enumerator))) {
    return fail(AudioPlaybackOutcome::Failed, "audio endpoint enumerator unavailable");
  }
  HRESULT hr = S_OK;
  ComPtr<IMMDevice> device;
  hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf());
  if (FAILED(hr) || device == nullptr) {
    // 这台机器没有可用的默认播放设备（无声卡 / 全被禁用）。
    return fail(AudioPlaybackOutcome::NoDevice, "no default playback device");
  }
  ComPtr<IAudioClient> client;
  hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                        reinterpret_cast<void**>(client.GetAddressOf()));
  if (FAILED(hr) || client == nullptr) {
    return fail(AudioPlaybackOutcome::Failed, "audio client activation failed");
  }
  WAVEFORMATEX format = mf_detail::MakePcmWaveFormat(channels, rate);  // AUTOCONVERTPCM + SRC_DEFAULT_QUALITY：设备混音格式（常见 48k 立体声浮点）与本端
  // 48k/16bit/单声道或立体声 不同也没关系，转换交给音频引擎（与采集侧同一条判断）。
  const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                      AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
  hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kRenderBufferDuration, 0, &format,
                          nullptr);
  if (hr == AUDCLNT_E_DEVICE_IN_USE || hr == AUDCLNT_E_EXCLUSIVE_MODE_ONLY) {
    return fail(AudioPlaybackOutcome::Busy, "playback device is in use by an exclusive client");
  }
  if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_NOT_INITIALIZED) {
    return fail(AudioPlaybackOutcome::NoDevice, "playback device disappeared");
  }
  if (FAILED(hr)) {
    NoteHr("audio_player", "Initialize", hr, nullptr);
    return fail(AudioPlaybackOutcome::Failed, "playback device rejected the PCM format");
  }
  ComPtr<IAudioRenderClient> render;
  hr = client->GetService(__uuidof(IAudioRenderClient),
                          reinterpret_cast<void**>(render.GetAddressOf()));
  if (FAILED(hr) || render == nullptr) {
    return fail(AudioPlaybackOutcome::Failed, "render client unavailable");
  }
  audio_event_ = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
  stop_event_ = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (audio_event_ == nullptr || stop_event_ == nullptr) {
    return fail(AudioPlaybackOutcome::Failed, "event creation failed");
  }
  hr = client->SetEventHandle(audio_event_);
  if (FAILED(hr)) {
    return fail(AudioPlaybackOutcome::Failed, "SetEventHandle failed");
  }
  hr = client->Start();
  if (FAILED(hr)) {
    NoteHr("audio_player", "Start", hr, nullptr);
    return fail(AudioPlaybackOutcome::Failed, "audio client start failed");
  }
  audio_client_ = client;
  render_client_ = render;
  return AudioPlaybackOutcome::Started;
}

void WasapiAacPlayer::Submit(std::uint64_t seq, const std::uint8_t* data, std::size_t size,
                             std::uint16_t duration_ms) {
  if (decoder_ == nullptr || data == nullptr || size == 0) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    ++submitted_;
  }
  // 打包 sample 的唯一实现（与 H.264 解码器喂 Annex-B 同一份）：手抄一遍的结果是
  // 某个字段（容量校验 / SetCurrentLength / 时间戳）只在一条路径上被记得。
  ComPtr<IMFSample> sample;
  const Status packed = mf_detail::MakeSampleFromBytes(data, size, 0, &sample);
  if (!IsOk(packed) || sample == nullptr) {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    ++decode_errors_;
    return;
  }
  HRESULT hr = decoder_->ProcessInput(0, sample.Get(), 0);
  if (hr == MF_E_NOTACCEPTING) {
    // 上一帧的输出还没排空：先排空再喂（不丢这一帧 —— 丢了就是一帧可听的缺口）。
    (void)DrainOutput(seq, duration_ms);
    hr = decoder_->ProcessInput(0, sample.Get(), 0);
  }
  if (FAILED(hr)) {
    NoteHr("audio_player", "ProcessInput", hr, nullptr);
    std::lock_guard<std::mutex> lock(stats_mutex_);
    ++decode_errors_;
    return;
  }
  (void)DrainOutput(seq, duration_ms);
}

bool WasapiAacPlayer::DrainOutput(std::uint64_t seq, std::uint16_t duration_ms) {
  for (;;) {
    MFT_OUTPUT_STREAM_INFO info{};
    if (decoder_->GetOutputStreamInfo(0, &info) != S_OK) {
      return false;
    }
    const bool provides = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
    ComPtr<IMFSample> sample;
    ComPtr<IMFMediaBuffer> buffer;
    if (!provides) {
      const DWORD capacity = info.cbSize > 0 ? info.cbSize : out_rate_ * out_channels_ * 2u / 10u;
      if (output_sample_ == nullptr || output_capacity_ < capacity) {
        output_sample_.Reset();
        output_buffer_.Reset();
        if (FAILED(::MFCreateSample(output_sample_.GetAddressOf())) ||
            FAILED(::MFCreateMemoryBuffer(capacity, output_buffer_.GetAddressOf()))) {
          return false;
        }
        output_sample_->AddBuffer(output_buffer_.Get());
        output_capacity_ = capacity;
      }
      sample = output_sample_;
      buffer = output_buffer_;
      buffer->SetCurrentLength(0);
    }
    MFT_OUTPUT_DATA_BUFFER data{};
    data.dwStreamID = 0;
    data.pSample = sample.Get();
    DWORD status = 0;
    const HRESULT hr = decoder_->ProcessOutput(0, 1, &data, &status);
    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
      return true;
    }
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
      // 解码器中途要求重协商（ASC 变化 / 第一次出数据）。按当前输入重建 PCM 输出类型。
      ComPtr<IMFMediaType> type;
      if (!IsOk(MakePcmType(out_rate_, out_channels_, &type)) ||
          FAILED(decoder_->SetOutputType(0, type.Get(), 0))) {
        return false;
      }
      continue;
    }
    if (FAILED(hr)) {
      NoteHr("audio_player", "ProcessOutput", hr, nullptr);
      std::lock_guard<std::mutex> lock(stats_mutex_);
      ++decode_errors_;
      return false;
    }
    IMFSample* out_sample = data.pSample != nullptr ? data.pSample : sample.Get();
    if (out_sample != nullptr) {
      ComPtr<IMFMediaBuffer> out_buffer;
      if (SUCCEEDED(out_sample->ConvertToContiguousBuffer(out_buffer.GetAddressOf())) &&
          out_buffer != nullptr) {
        BYTE* bytes = nullptr;
        DWORD length = 0;
        if (SUCCEEDED(out_buffer->Lock(&bytes, nullptr, &length)) && bytes != nullptr) {
          // 抖动缓冲按 int16 样本计数（交错）：立体声一帧是 frames×2 个样本，
          // 以前按 frames 传只塞进去一半（左声道的前半段），右声道与后半段全丢。
          const std::size_t samples = length / 2u;
          if (samples > 0) {
            jitter_.Push(seq, reinterpret_cast<const std::int16_t*>(bytes), samples,
                         duration_ms);
            std::lock_guard<std::mutex> lock(stats_mutex_);
            ++decoded_;
          }
          out_buffer->Unlock();
        }
      }
    }
    if (data.pSample != nullptr && data.pSample != sample.Get()) {
      data.pSample->Release();
    }
  }
}

void WasapiAacPlayer::RenderLoop() {
  // 渲染线程自己的 COM 单元：IAudioRenderClient 是 COM 对象，不初始化就是 CO_E_NOTINITIALIZED。
  (void)::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const HANDLE waits[2] = {stop_event_, audio_event_};
  std::uint32_t buffer_frames = 0;
  if (audio_client_ != nullptr) {
    audio_client_->GetBufferSize(&buffer_frames);
  }
  // 等待出错（WAIT_FAILED）与"超时且设备已失效"都要落成 DeviceLost：只靠 RenderOnce 判的话，
  // 设备被失效之后渲染事件再也不会来，线程会在超时分支里永远空转，会话层一直显示正在播放。
  bool wait_failed = false;
  const auto idle_check = [this]() {
    if (!running_.load() || audio_client_ == nullptr) {
      return true;
    }
    UINT32 padding = 0;
    if (FAILED(audio_client_->GetCurrentPadding(&padding))) {
      std::printf("audio_playout device_lost while idle\n");
      std::fflush(stdout);
      return false;
    }
    return true;
  };
  mf_detail::RunAudioLoop(&running_, waits, &wait_failed, [this, buffer_frames]() {
    return RenderOnce(buffer_frames);
  }, idle_check);
  if (wait_failed) {
    device_lost_.store(true);
  }
  (void)::CoUninitialize();
}

// 引擎给了一拍：把能塞的帧填进去。返回 false = 设备没了（线程收工）。
bool WasapiAacPlayer::RenderOnce(std::uint32_t buffer_frames) {
  if (audio_client_ == nullptr || render_client_ == nullptr) {
    return false;
  }
  UINT32 padding = 0;
  const HRESULT padding_hr = audio_client_->GetCurrentPadding(&padding);
  if (FAILED(padding_hr)) {
    // 设备失效时 GetCurrentPadding 会**每一拍都失败**。把它当成"缓冲还满"就会永远返回
    // true：渲染线程空转、会话层以为还在播，而用户什么都听不到（再点一次也起不来）。
    std::printf("audio_playout device_lost while padding hr=0x%08lx\n",
                static_cast<unsigned long>(padding_hr));
    std::fflush(stdout);
    device_lost_.store(true);
    return false;
  }
  if (buffer_frames <= padding) {
    return true;  // 缓冲还满：这一拍没地方写，继续等
  }
  const UINT32 available = buffer_frames - padding;
  BYTE* target = nullptr;
  if (FAILED(render_client_->GetBuffer(available, &target)) || target == nullptr) {
    // 设备被切走/被卸载：按"设备没了"收工，让下一帧 audio_state 重新起播。
    // 这里不假装继续写静音 —— 那会让用户以为对端在安静，实际上播放设备已经没了。
    std::printf("audio_playout device_lost while rendering\n");
    std::fflush(stdout);
    device_lost_.store(true);
    return false;
  }
  const std::size_t want = static_cast<std::size_t>(available) * out_channels_;
  const std::size_t real = jitter_.Pull(reinterpret_cast<std::int16_t*>(target), want);
  (void)render_client_->ReleaseBuffer(available, 0);
  if (real > 0) {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    played_samples_ += real / (out_channels_ > 0 ? out_channels_ : 1);
  }
  return true;
}

void WasapiAacPlayer::CloseAll() {
  if (decoder_ != nullptr) {
    if (stream_started_) {
      decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
      decoder_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
      stream_started_ = false;
    }
    decoder_.Reset();
  }
  output_sample_.Reset();
  output_buffer_.Reset();
  output_capacity_ = 0;
  audio_client_.Reset();
  render_client_.Reset();
  if (audio_event_ != nullptr) {
    ::CloseHandle(audio_event_);
    audio_event_ = nullptr;
  }
  if (stop_event_ != nullptr) {
    ::CloseHandle(stop_event_);
    stop_event_ = nullptr;
  }
}

void WasapiAacPlayer::Stop() {
  if (running_.load()) {
    running_.store(false);
    if (stop_event_ != nullptr) {
      ::SetEvent(stop_event_);
    }
    if (render_thread_.joinable()) {
      render_thread_.join();
    }
  }
  if (audio_client_ != nullptr) {
    (void)audio_client_->Stop();
  }
  CloseAll();
  jitter_.Reset();
  ReleaseMfOnce();
}

// 只释放**自己拿到的那一份** MF 引用；没拿到过就是空操作（见 mf_acquired_ 的注释）。
void WasapiAacPlayer::ReleaseMfOnce() {
  if (!mf_acquired_) {
    return;
  }
  mf_acquired_ = false;
  ReleaseMf();
}

AudioPlaybackStats WasapiAacPlayer::Stats() const {
  AudioPlaybackStats stats{};
  const AudioJitterStats jitter = jitter_.stats();
  stats.jitter_ms = jitter.jitter_ms;
  stats.silence_samples = jitter.silence_samples;
  stats.late_dropped = jitter.late_dropped;
  stats.overflow_dropped = jitter.overflow_dropped;
  std::lock_guard<std::mutex> lock(stats_mutex_);
  stats.submitted_frames = submitted_;
  stats.decoded_frames = decoded_;
  stats.played_frames = played_samples_;
  stats.decode_errors = decode_errors_;
  return stats;
}

}  // namespace

Status CreateAudioPlaybackBackend(AudioPlaybackBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  const Status com = mf_detail::EnsureCom();
  if (!IsOk(com)) {
    std::fprintf(stderr, "audio_playout platform=windows supported=0 reason=com_init_failed\n");
    return Status::Internal;
  }
  *out = new WasapiAacPlayer();
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
