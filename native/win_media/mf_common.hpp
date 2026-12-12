#pragma once

// 平台层内部共用件（只给 native/win_media 的 MF 实现用，header-only，不导出）。
//
// 为什么抽出来：encoder_mf.cpp 与 decoder_mf.cpp 在「进程级 MF 初始化、同步 MFT 选型、
// 媒体类型/样本构造、ProcessOutput 结果归类、HRESULT→Status 映射」上是逐行同构的。
// 两份副本各自演化必然漂移（典型事故：一边补了 MF_TRANSFORM_ASYNC_UNLOCK，另一边漏了，
// 于是同一个系统上编码能跑、解码永久 NEED_MORE_INPUT），也过不了仓库的复制检测门禁。
//
// 这里只收敛**无状态/纯管线**的部分；编码状态机（包队列、SPS/PPS 前置、码率切换）与
// 解码状态机（裁剪、重排序、耗尽）仍各自留在平台实现里 —— 它们的差异是业务差异，不合并。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <audioclient.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <mmdeviceapi.h>

#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/encoder.hpp"

namespace nycdesk {
namespace media {
namespace mf_detail {

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------------------
// HRESULT → Status
// ---------------------------------------------------------------------------
// MF 的错误码合流到公共的 8 个状态；原始 HRESULT 由调用点写 last_hresult_。
inline Status FromHr(long hr) noexcept {
  if (hr >= 0) {
    return Status::Ok;
  }
  if (hr == E_INVALIDARG || hr == E_POINTER || hr == E_HANDLE || hr == MF_E_INVALIDSTREAMNUMBER) {
    return Status::InvalidArgument;
  }
  if (hr == MF_E_INVALIDMEDIATYPE || hr == MF_E_UNSUPPORTED_BYTESTREAM_TYPE ||
      hr == MF_E_TOPO_CODEC_NOT_FOUND || hr == MF_E_NO_MORE_TYPES || hr == E_NOTIMPL ||
      hr == E_NOINTERFACE) {
    return Status::NotSupported;
  }
  if (hr == MF_E_ATTRIBUTENOTFOUND || hr == MF_E_NOT_FOUND) {
    return Status::NotFound;
  }
  if (hr == MF_E_NOTACCEPTING) {
    return Status::Busy;
  }
  return Status::Internal;
}

// 统一错误落点：写回 last_hresult_（便于上层/调试器查看原始值），失败时写调试器。
inline void NoteHr(const char* tag, const char* stage, long hr, long* last_hresult) {
  if (last_hresult != nullptr) {
    *last_hresult = hr;
  }
  if (FAILED(hr)) {
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "[nycdesk][%s] %s failed hr=0x%08lX\n", tag, stage,
                  static_cast<unsigned long>(hr));
    ::OutputDebugStringA(buffer);
  }
}

// ---------------------------------------------------------------------------
// 进程级 MF 初始化（引用计数；MFShutdown 与 MFStartup 成对）
// ---------------------------------------------------------------------------
// 编码器与解码器共用同一份计数（header 里的 inline 变量在链接后只有一份）。
// COM 只初始化一次且**从不反初始化**：CoUninitialize 必须与 CoInitializeEx 同线程，
// 而实例可能在不同线程销毁；COM 的高位计数留在进程生命周期内是安全的。
inline std::mutex g_mf_mutex;
inline int g_mf_refs = 0;
inline std::once_flag g_com_once;
inline HRESULT g_com_hr = E_FAIL;

inline Status EnsureCom() noexcept {
  std::call_once(g_com_once, []() noexcept { g_com_hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED); });
  if (FAILED(g_com_hr) && g_com_hr != RPC_E_CHANGED_MODE) {
    return FromHr(g_com_hr);
  }
  // RPC_E_CHANGED_MODE：宿主已经以 STA 初始化过 COM，沿用即可（MFT 激活不要求 MTA）。
  return Status::Ok;
}

inline Status AcquireMf() noexcept {
  const Status com = EnsureCom();
  if (!IsOk(com)) {
    return com;
  }
  std::lock_guard<std::mutex> lock(g_mf_mutex);
  if (g_mf_refs == 0) {
    const HRESULT hr = ::MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(hr)) {
      return FromHr(hr);
    }
  }
  ++g_mf_refs;
  return Status::Ok;
}

inline void ReleaseMf() noexcept {
  std::lock_guard<std::mutex> lock(g_mf_mutex);
  if (g_mf_refs <= 0) {
    return;
  }
  if (--g_mf_refs == 0) {
    ::MFShutdown();
  }
}

// ---------------------------------------------------------------------------
// 同步 MFT 选型
// ---------------------------------------------------------------------------
// 优先 SYNCMFT|SORTANDFILTER（ProcessInput/ProcessOutput 不需要事件循环）；个别系统上该
// 过滤会返回 0 个，回退 ALL（文档明确 SORTANDFILTER 不能与 ALL 组合，所以回退只带 ALL）。
// 激活失败逐个尝试，直到拿到一个实例；所有 IMFActivate 与枚举数组都要释放。
// 带显式枚举标志的版本。硬件编码器必须用 MFT_ENUM_FLAG_HARDWARE 枚举：
// 不带这个标志时 MFTEnumEx 返回的是系统默认（通常是软件 MFT），"硬件"就只是日志里的一句话。
// 同理，MFT_ENUM_FLAG_SYNCMFT 也不能少 —— 异步 MFT 要额外的事件循环，本层不支持。
// major_type 默认视频：当前唯一的不同用户是 AAC 编码器（MFMediaType_Audio）。
// 硬件 MFT 不再按属性排序（2026-12-09 NYCD-200）：低延迟标志由 ConfigureSyncTransform 统一
// 打开（MF_LOW_LATENCY），激活期读到的全是 0，按它排序等于没排；真正决定体验的是「用不用
// 硬编」，那一层在 encoder_choice 上。这里只保留一条决策日志：最后激活成功的是哪一颗。

inline Status ActivateSyncTransformWithFlags(REFGUID category, const GUID& input_subtype,
                                             const GUID& output_subtype, UINT32 enum_flags,
                                             ComPtr<IMFTransform>* out,
                                             IMFActivate*** activations_out = nullptr,
                                             UINT32* count_out = nullptr,
                                             const GUID& major_type = MFMediaType_Video,
                                             bool log_pick = false) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  out->Reset();
  MFT_REGISTER_TYPE_INFO input_info{major_type, input_subtype};
  MFT_REGISTER_TYPE_INFO output_info{major_type, output_subtype};

  IMFActivate** activations = nullptr;
  UINT32 count = 0;
  const HRESULT hr = ::MFTEnumEx(category, enum_flags, &input_info, &output_info, &activations, &count);
  if (FAILED(hr) || activations == nullptr || count == 0) {
    if (activations != nullptr) {
      ::CoTaskMemFree(activations);
    }
    return Status::NotSupported;
  }
  for (UINT32 index = 0; index < count && out->Get() == nullptr; ++index) {
    IMFTransform* raw = nullptr;
    if (FAILED(activations[index]->ActivateObject(IID_PPV_ARGS(&raw))) || raw == nullptr) {
      continue;
    }
    out->Attach(raw);
    if (log_pick) {
      LPWSTR name = nullptr;
      activations[index]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, nullptr);
      std::printf("encoder_pick index=%u name=%ls\n", static_cast<unsigned>(index),
                  name != nullptr ? name : L"?");
      ::CoTaskMemFree(name);
      std::fflush(stdout);
    }
  }
  if (activations_out != nullptr && count_out != nullptr) {
    *activations_out = activations;
    *count_out = count;
    return out->Get() != nullptr ? Status::Ok : Status::NotSupported;
  }
  for (UINT32 index = 0; index < count; ++index) {
    activations[index]->Release();
  }
  ::CoTaskMemFree(activations);
  return out->Get() != nullptr ? Status::Ok : Status::NotSupported;
}

inline Status ActivateSyncTransform(REFGUID category, const GUID& input_subtype, const GUID& output_subtype,
                                    ComPtr<IMFTransform>* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  out->Reset();
  MFT_REGISTER_TYPE_INFO input_info{MFMediaType_Video, input_subtype};
  MFT_REGISTER_TYPE_INFO output_info{MFMediaType_Video, output_subtype};

  IMFActivate** activations = nullptr;
  UINT32 count = 0;
  HRESULT hr = ::MFTEnumEx(category, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &input_info,
                           &output_info, &activations, &count);
  if (FAILED(hr) || count == 0) {
    if (activations != nullptr) {
      ::CoTaskMemFree(activations);
      activations = nullptr;
    }
    count = 0;
    hr = ::MFTEnumEx(category, MFT_ENUM_FLAG_ALL, &input_info, &output_info, &activations, &count);
  }
  if (FAILED(hr) || activations == nullptr || count == 0) {
    if (activations != nullptr) {
      ::CoTaskMemFree(activations);
    }
    return Status::NotSupported;
  }

  for (UINT32 index = 0; index < count && out->Get() == nullptr; ++index) {
    IMFTransform* raw = nullptr;
    if (SUCCEEDED(activations[index]->ActivateObject(IID_PPV_ARGS(&raw))) && raw != nullptr) {
      out->Attach(raw);
    }
  }
  for (UINT32 index = 0; index < count; ++index) {
    activations[index]->Release();
  }
  ::CoTaskMemFree(activations);
  return out->Get() != nullptr ? Status::Ok : Status::NotSupported;
}

// 同步用法开关。`reject_async=true` 时**不接受异步 MFT**（编码器走这一条）；默认 false
// 保留旧的"解锁异步 MFT 当同步用"，解码/播放/能力探测仍然需要它。
//
// 为什么编码器必须拒绝（2026-12-12，三次现场 + 本机复现）：NVIDIA 的 H.264 编码 MFT
// 是异步的（`encoder_mf transform_async=1`）。`MF_TRANSFORM_ASYNC_UNLOCK` 不是给生产
// 用法准备的逃生门：解锁之后我们仍然用同步 API（ProcessInput/ProcessOutput/FLUSH/
// SetOutputType/释放），而它内部的 RTWorkQ 工作线程还活着 —— 崩溃栈是
// `RTWorkQ!… → nvEncMFTH264x.dll!…`，崩溃点分别是 read 0xffffffffffffffff、write 0x24，
// 时间点正好在 viewport 改分辨率（Configure/释放）之后 0～数毫秒。软件 MFT
// (`transform_async=0`) 走同一条路径从未复现，所以这不是"锁偶发"，是"异步 MFT 被当作
// 同步用"这一件事本身不成立。真正的异步支持要做事件循环（METransformNeedInput /
// HaveOutput + Drain 收尾），在那之前唯一诚实的做法是：**不要用它**，让上层回退到软编。
//
// MF_LOW_LATENCY 仍然在这里设（必须在 SetOutputType 之前，MFT 协商输出类型时读取）。
inline Status ConfigureSyncTransform(IMFTransform* transform, bool reject_async = false) {
  if (transform == nullptr) {
    return Status::InvalidArgument;
  }
  ComPtr<IMFAttributes> attributes;
  if (SUCCEEDED(transform->GetAttributes(attributes.GetAddressOf())) && attributes) {
    attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
    UINT32 is_async = 0;
    if (SUCCEEDED(attributes->GetUINT32(MF_TRANSFORM_ASYNC, &is_async)) && is_async != 0) {
      if (reject_async) {
        return Status::NotSupported;
      }
      // 必须是 TRUE：MF_TRANSFORM_ASYNC_UNLOCK = TRUE 才是"解锁这个异步 MFT，允许同步用法"。
      // 写 FALSE 等于什么都没做，锁定状态下 SetOutputType/SetInputType 会回
      // MF_E_TRANSFORM_ASYNC_LOCKED（0xC00D6D77）—— 而软件 MFT 不是异步的，所以这个错
      // 只在硬件编码器上暴露（2026-12-01 A/B 现场）。
      if (FAILED(attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE))) {
        return Status::NotSupported;
      }
    }
  }
  return Status::Ok;
}

// SetInputType 的统一错误落点（编码器/解码器各有一处，逐行相同）。
inline Status SetInputTypeVerified(IMFTransform* transform, IMFMediaType* type, const char* tag,
                                   const char* stage, long* last_hresult) {
  const HRESULT hr = transform->SetInputType(0, type, 0);
  if (FAILED(hr)) {
    NoteHr(tag, stage, hr, last_hresult);
    return FromHr(hr);
  }
  return Status::Ok;
}

// ---------------------------------------------------------------------------
// 媒体类型构造
// ---------------------------------------------------------------------------
// width/height/fps 为 0 时跳过对应属性：解码器的输入类型只需 major/subtype/interlace，
// 实际尺寸由 SPS 决定；编码器则要完整的尺寸/帧率/像素宽高比。
inline Status MakeVideoType(const GUID& subtype, UINT32 width, UINT32 height, UINT32 fps,
                            ComPtr<IMFMediaType>* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  ComPtr<IMFMediaType> type;
  HRESULT hr = ::MFCreateMediaType(type.GetAddressOf());
  if (SUCCEEDED(hr)) {
    hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetGUID(MF_MT_SUBTYPE, subtype);
  }
  if (SUCCEEDED(hr)) {
    hr = type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  }
  if (SUCCEEDED(hr) && width != 0 && height != 0) {
    hr = MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, width, height);
  }
  if (SUCCEEDED(hr) && fps != 0) {
    hr = MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, fps, 1);
  }
  if (SUCCEEDED(hr) && width != 0) {
    hr = MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  }
  if (FAILED(hr)) {
    return FromHr(hr);
  }
  *out = type;
  return Status::Ok;
}

// ---------------------------------------------------------------------------
// 样本构造
// ---------------------------------------------------------------------------
// Core Audio 的两件共用件（采集与播放各一份，逐字相同 → 只留一份）
// ---------------------------------------------------------------------------
// 为什么放这里而不是各自留一份：`CoCreateInstance(MMDeviceEnumerator)` 与
// `WAVEFORMATEX` 的字段拼装都是"错了就 AUIDCLNT_E_UNSUPPORTED_FORMAT"的那类代码，
// 两份副本里只要有一份把 nBlockAlign 写漏，症状是某台设备上采集能跑、播放初始化失败。
inline Status CreateEndpointEnumerator(ComPtr<IMMDeviceEnumerator>* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  ComPtr<IMMDeviceEnumerator> enumerator;
  const HRESULT hr =
      ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                         __uuidof(IMMDeviceEnumerator),
                         reinterpret_cast<void**>(enumerator.GetAddressOf()));
  if (FAILED(hr) || enumerator == nullptr) {
    return Status::Internal;
  }
  *out = enumerator;
  return Status::Ok;
}

// 采集环与渲染环的等待骨架：收工句柄 / "引擎有数据"句柄 / 超时 / 等待本身出错。
// 两份环里的处置必须一致 —— 采集把"等待出错"当设备没了（否则用户对着不出声的麦克风），
// 播放把超时当"引擎还没给节拍"（不是设备消失）。这些判据只写一次。
enum class WaitOutcome { Stop, Ready, Timeout, Error };

inline WaitOutcome WaitForAudioWork(const HANDLE waits[2]) {
  const DWORD waited = ::WaitForMultipleObjects(2, waits, FALSE, 100);
  if (waited == WAIT_OBJECT_0) {
    return WaitOutcome::Stop;
  }
  if (waited == WAIT_TIMEOUT) {
    return WaitOutcome::Timeout;
  }
  if (waited == WAIT_OBJECT_0 + 1) {
    return WaitOutcome::Ready;
  }
  return WaitOutcome::Error;
}

// 采集环与渲染环的整圈骨架：等一次 → 收工就停；超时继续等；等待出错按"设备没了"。
// on_ready 返回 false = 这一处理完就该退出（设备消失 / 收工信号）。
// 返回值与 out_device_lost 一起区分三种结局，调用方不必各写一遍判据。
// on_timeout（可选）：等待超时那一拍的回调，返回 false = 设备没了、线程该退出。
// 为什么需要它：共享模式下渲染事件停了**不会**进 on_ready —— 如果只在那里判设备，设备被
// 失效之后线程会一直空转（每 100 ms 一次 WAIT_TIMEOUT），会话层永远等不到 DeviceLost。
template <typename OnReady>
inline bool RunAudioLoop(std::atomic<bool>* running, const HANDLE waits[2], bool* out_device_lost,
                         OnReady on_ready,
                         const std::function<bool()>& on_timeout = std::function<bool()>()) {
  if (running == nullptr || waits == nullptr) {
    return false;
  }
  for (;;) {
    const WaitOutcome step = WaitForAudioWork(waits);
    if (!running->load() || step == WaitOutcome::Stop) {
      return false;
    }
    if (step == WaitOutcome::Timeout) {
      if (on_timeout && !on_timeout()) {
        if (out_device_lost != nullptr) {
          *out_device_lost = true;
        }
        return false;
      }
      continue;
    }
    if (step != WaitOutcome::Ready) {
      if (out_device_lost != nullptr) {
        *out_device_lost = true;
      }
      return false;
    }
    if (!on_ready()) {
      return false;
    }
  }
}

// 16 bit PCM 的 WAVEFORMATEX（采集与播放都请求"48 kHz / 16 bit / 单声道"这一份）。
inline WAVEFORMATEX MakePcmWaveFormat(std::uint16_t channels, std::uint32_t sample_rate) {
  WAVEFORMATEX format = {};
  format.wFormatTag = WAVE_FORMAT_PCM;
  format.nChannels = channels;
  format.nSamplesPerSec = sample_rate;
  format.wBitsPerSample = 16;
  format.nBlockAlign = static_cast<WORD>(format.nChannels * format.wBitsPerSample / 8);
  format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
  format.cbSize = 0;
  return format;
}

// ---------------------------------------------------------------------------
// 建 sample + 一块容量 capacity 的内存缓冲并绑定。buffer 可传 nullptr（调用方不复用）。
inline Status CreateMemorySample(std::size_t capacity, ComPtr<IMFSample>* out_sample,
                                 ComPtr<IMFMediaBuffer>* out_buffer) {
  if (out_sample == nullptr) {
    return Status::InvalidArgument;
  }
  if (capacity == 0) {
    capacity = 1;
  }
  if (capacity > static_cast<std::size_t>(MAXDWORD)) {
    return Status::NotSupported;
  }
  ComPtr<IMFSample> sample;
  ComPtr<IMFMediaBuffer> buffer;
  HRESULT hr = ::MFCreateSample(sample.GetAddressOf());
  if (SUCCEEDED(hr)) {
    hr = ::MFCreateMemoryBuffer(static_cast<DWORD>(capacity), buffer.GetAddressOf());
  }
  if (SUCCEEDED(hr)) {
    hr = sample->AddBuffer(buffer.Get());
  }
  if (FAILED(hr)) {
    return FromHr(hr);
  }
  *out_sample = sample;
  if (out_buffer != nullptr) {
    *out_buffer = buffer;
  }
  return Status::Ok;
}

// MFT 不自带 sample 时的输出缓冲：缓存复用，容量不够就扩到至少 min_capacity。
// H.264 与 AAC 两个编码器的 ensure_sample 回调逐字相同，所以判据只留这一份。
inline Status EnsureOutputSample(ComPtr<IMFSample>* cache, DWORD cb_size, std::size_t min_capacity,
                                 IMFSample** out) {
  if (cache == nullptr || out == nullptr) {
    return Status::InvalidArgument;
  }
  if (cache->Get() == nullptr) {
    const std::size_t wanted = std::max<std::size_t>(static_cast<std::size_t>(cb_size), min_capacity);
    const Status created = CreateMemorySample(wanted, cache, nullptr);
    if (!IsOk(created)) {
      return created;
    }
  }
  *out = cache->Get();
  return Status::Ok;
}

// 把一段字节拷进新 sample（解码器喂 Annex-B 用）。时间戳单位 100ns。
inline Status MakeSampleFromBytes(const std::uint8_t* data, std::size_t size, std::uint64_t pts_us,
                                  ComPtr<IMFSample>* out_sample) {
  if (data == nullptr || size == 0 || out_sample == nullptr) {
    return Status::InvalidArgument;
  }
  if (size > static_cast<std::size_t>(MAXDWORD)) {
    return Status::InvalidArgument;
  }
  ComPtr<IMFSample> sample;
  ComPtr<IMFMediaBuffer> buffer;
  HRESULT hr = ::MFCreateSample(sample.GetAddressOf());
  if (SUCCEEDED(hr)) {
    hr = ::MFCreateMemoryBuffer(static_cast<DWORD>(size), buffer.GetAddressOf());
  }
  if (FAILED(hr)) {
    return FromHr(hr);
  }

  BYTE* destination = nullptr;
  DWORD capacity = 0;
  DWORD current = 0;
  hr = buffer->Lock(&destination, &capacity, &current);
  if (FAILED(hr) || destination == nullptr || capacity < size) {
    if (SUCCEEDED(hr)) {
      buffer->Unlock();
    }
    return FAILED(hr) ? FromHr(hr) : Status::Internal;
  }
  std::memcpy(destination, data, size);
  buffer->Unlock();
  hr = buffer->SetCurrentLength(static_cast<DWORD>(size));
  if (SUCCEEDED(hr)) {
    hr = sample->AddBuffer(buffer.Get());
  }
  if (SUCCEEDED(hr)) {
    hr = sample->SetSampleTime(static_cast<LONGLONG>(pts_us) * 10);  // 100ns
  }
  if (FAILED(hr)) {
    return FromHr(hr);
  }
  *out_sample = sample;
  return Status::Ok;
}

// ---------------------------------------------------------------------------
// 流控消息（BEGIN_STREAMING + START_OF_STREAM 必须成对）
// ---------------------------------------------------------------------------
inline Status StartStreaming(IMFTransform* transform, long* raw_hr) {
  HRESULT hr = transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
  if (SUCCEEDED(hr)) {
    hr = transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
  }
  if (raw_hr != nullptr) {
    *raw_hr = hr;
  }
  return FromHr(hr);
}

inline Status FlushCommand(IMFTransform* transform, long* raw_hr) {
  const HRESULT hr = transform->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
  if (raw_hr != nullptr) {
    *raw_hr = hr;
  }
  return FromHr(hr);
}

inline Status DrainCommand(IMFTransform* transform, long* raw_hr) {
  const HRESULT hr = transform->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
  if (raw_hr != nullptr) {
    *raw_hr = hr;
  }
  return FromHr(hr);
}

// 带错误落点的流控：平台实现里「调用 → 判错 → NoteHr → 返回」是重复度最高的一段，
// 原始 HRESULT 统一写 last_hresult（stage 由调用方给出，便于区分 START/FLUSH 场景）。
inline Status StartStreamingLogged(IMFTransform* transform, const char* tag, const char* stage,
                                   long* last_hresult) {
  long raw_hr = 0;
  const Status status = StartStreaming(transform, &raw_hr);
  if (!IsOk(status)) {
    NoteHr(tag, stage, raw_hr, last_hresult);
  }
  return status;
}

inline Status FlushLogged(IMFTransform* transform, const char* tag, const char* stage, long* last_hresult) {
  long raw_hr = 0;
  const Status status = FlushCommand(transform, &raw_hr);
  if (!IsOk(status)) {
    NoteHr(tag, stage, raw_hr, last_hresult);
  }
  return status;
}

// ---------------------------------------------------------------------------
// 输入/输出泵（Pipeline 级共性，不含业务分支）
// ---------------------------------------------------------------------------
// 输入队列满（MF_E_NOTACCEPTING）时先调用 drain 取空输出再重试一次；仍满才是真的忙。
template <typename DrainFn>
inline Status SubmitInput(IMFTransform* transform, IMFSample* sample, long* last_hresult,
                          DrainFn&& drain) {
  long hr = transform->ProcessInput(0, sample, 0);
  if (hr == MF_E_NOTACCEPTING) {
    drain();
    hr = transform->ProcessInput(0, sample, 0);
  }
  if (last_hresult != nullptr) {
    *last_hresult = hr;
  }
  if (hr == MF_E_NOTACCEPTING) {
    return Status::Busy;
  }
  return FromHr(hr);
}

// SubmitInput + 「Busy 原样返回、其它失败写调试器」：Encode/Decode 对外语义一致。
template <typename DrainFn>
inline Status SubmitFrame(IMFTransform* transform, IMFSample* sample, const char* tag, long* last_hresult,
                          DrainFn&& drain) {
  const Status submitted = SubmitInput(transform, sample, last_hresult, std::forward<DrainFn>(drain));
  if (submitted == Status::Busy) {
    return Status::Busy;
  }
  if (!IsOk(submitted)) {
    NoteHr(tag, "ProcessInput", last_hresult != nullptr ? *last_hresult : 0, nullptr);
    return submitted;
  }
  return Status::Ok;
}

// 一次 ProcessOutput 的结果归类。pEvents 一律在这里释放，调用方不用管。
enum class OutputKind : std::uint8_t { kFrame, kNeedMoreInput, kStreamChange, kFailed };

struct OutputRequest {
  MFT_OUTPUT_DATA_BUFFER data{};
  DWORD cb_size{0};
  bool provides_samples{false};
};

// 查询输出流信息并准备 MFT_OUTPUT_DATA_BUFFER。provided 只在 MFT 不自带 sample 时使用。
inline Status PrepareOutputRequest(IMFTransform* transform, IMFSample* provided, OutputRequest* request,
                                   long* raw_hr) {
  if (request == nullptr) {
    return Status::InvalidArgument;
  }
  MFT_OUTPUT_STREAM_INFO info{};
  const HRESULT hr = transform->GetOutputStreamInfo(0, &info);
  if (raw_hr != nullptr) {
    *raw_hr = hr;
  }
  if (FAILED(hr)) {
    return FromHr(hr);
  }
  request->cb_size = info.cbSize;
  request->provides_samples = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
  request->data.dwStreamID = 0;
  request->data.pSample = request->provides_samples ? nullptr : provided;
  return Status::Ok;
}

inline OutputKind RunOutput(IMFTransform* transform, OutputRequest* request, Status* error, long* raw_hr) {
  DWORD status = 0;
  const HRESULT hr = transform->ProcessOutput(0, 1, &request->data, &status);
  if (raw_hr != nullptr) {
    *raw_hr = hr;
  }
  if (request->data.pEvents != nullptr) {
    request->data.pEvents->Release();
    request->data.pEvents = nullptr;
  }
  if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
    return OutputKind::kNeedMoreInput;
  }
  if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
    return OutputKind::kStreamChange;
  }
  if (FAILED(hr)) {
    if (error != nullptr) {
      *error = FromHr(hr);
    }
    return OutputKind::kFailed;
  }
  if (request->data.pSample == nullptr) {
    return OutputKind::kNeedMoreInput;
  }
  return OutputKind::kFrame;
}

// 一次取输出的完整结果：kind + 错误 + 原始 HRESULT + 请求体 + 需要保活的 MFT 自带 sample。
struct OutputFetch {
  OutputKind kind{OutputKind::kFailed};
  Status error{Status::Ok};
  long raw_hr{0};
  const char* tag{nullptr};
  OutputRequest request;
  ComPtr<IMFSample> sample;  // kFrame 且 MFT 自带 sample 时接管所有权
};

// 查询输出信息 →（MFT 不自带 sample 时）调用 ensure_sample 准备缓冲 → ProcessOutput。
// ensure_sample(cb_size, out_sample) 只在 provides_samples == false 时调用。
template <typename EnsureSampleFn>
inline OutputFetch FetchOutput(IMFTransform* transform, const char* tag, EnsureSampleFn&& ensure_sample) {
  OutputFetch fetched;
  fetched.tag = tag;
  const Status prepared = PrepareOutputRequest(transform, nullptr, &fetched.request, &fetched.raw_hr);
  if (!IsOk(prepared)) {
    fetched.error = prepared;
    return fetched;
  }
  if (!fetched.request.provides_samples) {
    const Status ensured = ensure_sample(fetched.request.cb_size, &fetched.request.data.pSample);
    if (!IsOk(ensured)) {
      fetched.error = ensured;
      return fetched;
    }
  }
  fetched.kind = RunOutput(transform, &fetched.request, &fetched.error, &fetched.raw_hr);
  if (fetched.kind == OutputKind::kFrame && fetched.request.provides_samples) {
    fetched.sample.Attach(fetched.request.data.pSample);
  }
  return fetched;
}

// 处理与业务无关的两种结果：NEED_MORE_INPUT → NotFound；失败 → 记录并返回错误。
// 返回 Ok 表示确实拿到一帧，*frame 指向需要处理的 sample（自带或调用方提供的缓冲）。
inline Status TakeFrameSample(const OutputFetch* fetched, IMFSample** frame) {
  if (fetched->kind == OutputKind::kNeedMoreInput) {
    return Status::NotFound;
  }
  if (fetched->kind == OutputKind::kFailed) {
    NoteHr(fetched->tag, "ProcessOutput", fetched->raw_hr, nullptr);
    return fetched->error;
  }
  *frame = fetched->sample ? fetched->sample.Get() : fetched->request.data.pSample;
  return Status::Ok;
}

// 上限防止 MFT 行为异常时死循环；一帧输入最多产出少量包/帧。
template <typename PumpFn>
inline void DrainPending(int limit, PumpFn&& pump) {
  for (int index = 0; index < limit; ++index) {
    if (!IsOk(pump())) {
      return;
    }
  }
}

// 输出类型上的 MPEG 序列头（编码器缓存后前置到关键帧）。没有时返回 NotFound。
inline Status ReadSequencedBlob(IMFMediaType* type, std::vector<std::uint8_t>* blob) {
  if (type == nullptr || blob == nullptr) {
    return Status::InvalidArgument;
  }
  UINT32 blob_size = 0;
  HRESULT hr = type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &blob_size);
  if (FAILED(hr) || blob_size == 0) {
    // 有些 MFT 在第一次 ProcessOutput 之后才提供序列头；这里不当作错误。
    return Status::NotFound;
  }
  std::vector<std::uint8_t> header(blob_size);
  hr = type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, header.data(), blob_size, &blob_size);
  if (FAILED(hr)) {
    return FromHr(hr);
  }
  header.resize(blob_size);
  *blob = std::move(header);
  return Status::Ok;
}

// 平台实现的统一创建流程：AcquireMf → new → Configure → 失败回收。编码器/解码器入口逐行同构，
// 收敛在这里；Configure 的内部差异仍各留其类。
template <typename Base, typename Impl, typename ConfigT>
inline Status CreatePlatformInstance(const ConfigT& config, Base** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  const Status acquired = AcquireMf();
  if (!IsOk(acquired)) {
    return acquired;
  }
  Impl* instance = new (std::nothrow) Impl();
  if (instance == nullptr) {
    ReleaseMf();
    return Status::Internal;
  }
  const Status status = instance->Configure(config);
  if (!IsOk(status)) {
    instance->Shutdown();
    delete instance;
    return status;
  }
  *out = instance;
  return Status::Ok;
}

// 软件 MFT 的能力描述（不谎报硬编/硬解）。
inline EncoderCaps SoftwareCaps(std::uint32_t width, std::uint32_t height) {
  EncoderCaps result{};
  result.h264 = true;
  result.h265 = false;
  result.av1 = false;
  result.hardware = false;
  result.max_width = width;
  result.max_height = height;
  return result;
}

}  // namespace mf_detail

// 平台实现里大量 `return FromHr(hr);`，在 media 作用域统一引入，省掉每个 .cpp 的副本。
using mf_detail::FromHr;

}  // namespace media
}  // namespace nycdesk
