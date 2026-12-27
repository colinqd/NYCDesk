// Windows 音频采集：WASAPI 共享模式（schema_rev 24，NYCD-154）—— 麦克风（Capture 端点）
// 与扬声器 loopback（Render 端点，schema_rev 36 的 endpoint/source，NYCD-433 任务 B PR-2）。
//
// 为什么用 WASAPI 共享模式而不是独占：
//   * 共享模式不会把用户的会议软件/录音软件踢掉；独占模式会让"我用的时候你不能用"，
//     而远程协助的使用现场恰恰是用户正在开会的时候；
//   * 共享模式拿到的就是用户听到/说出的那份混音，不需要另装驱动或虚拟声卡。
//
// 为什么用 AUTOCONVERTPCM 把格式转换交给音频引擎：
//   设备混音格式千奇百怪（48k 立体声浮点、44.1k、5.1…），全在本文件里做重采样与声道下混
//   意味着一条"只有这条路会用"的 DSP 代码，错了一时听不出来（只是偶尔爆音）。AUTOCONVERTPCM
//   让音频引擎按我们请求的 48 kHz / 16 bit / 单声道 交出数据，平台层只搬字节。
//
// 为什么采集在**独立线程**里跑：IAudioCaptureClient 是"引擎攒够一段就通知你"的模型，
// 把等待放进会话主循环会让桌面流按音频节拍排队（与摄像头那条线程同一条理由）。
// 线程只负责把 PCM 搬进环形缓冲（[AudioPcmRing]，在 common）：主循环用 Acquire 取走，
// 取不到就是 NotFound（不是错误）。
//
// 设备消失（拔掉 / 驱动重置 / 被禁用）必须**如实上报**：GetBuffer / GetNextPacketSize 返回
// AUDCLNT_E_DEVICE_INVALIDATED 时置 device_lost 并停线程。**绝不**用持续交静音来续命 ——
// 主控端会以为对端在安静地说话，实际上麦克风早就没了（这正是本轮需求点名的错法）。
//
// 平台层边界：本文件只调 OS API，不出现协议枚举 / 错误码字符串。拒绝（系统隐私开关）、
// 被占用、无设备三种结果通过 AudioStartOutcome 交给会话层翻译。

#include "mf_common.hpp"

#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <propvarutil.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "nycdesk/media/audio.hpp"
#include "nycdesk/media/audio_pcm_ring.hpp"
#include "win_internal.hpp"

namespace nycdesk {
namespace media {
namespace {

using mf_detail::ComPtr;

// 引擎缓冲 100 ms：共享模式的事件驱动节奏由引擎决定（通常 10 ms 一次），100 ms 的缓冲
// 足以吸收一次调度抖动，又不至于让"设备上真正在说话"到"我们拿到"之间多出可感知的延迟。
constexpr REFERENCE_TIME kEngineBufferDuration = 100ll * 10000ll;  // 100 ms（100ns 单位）

// 环形缓冲上限 = 1 秒。超过就丢最旧的（见 AudioPcmRing::Push）：这里丢的是"还没被主循环
// 取走的过期数据"，留着只会把延迟越推越大。
constexpr std::size_t kRingCapacityFrames = kAudioSampleRate;

// loopback 轮询间隔：引擎不为 loopback 流发事件，10ms 一拍与共享模式的事件节奏同量级，
// 端到端延迟的下限不会被轮询粒度抬高。
constexpr DWORD kLoopbackPollMs = 10;

using EndpointList = std::vector<ComPtr<IMMDevice>>;

// 枚举一类端点上的所有活动设备。为什么按 flow 参数化而不是写两份：Enumerate 与 Start
// （按 id 反查设备）都要用，capture/render 两份几乎相同的循环迟早各自演化出不同的
// DEVICE_STATE 过滤。
Status CollectEndpoints(IMMDeviceEnumerator* enumerator, EDataFlow flow, EndpointList* out) {
  if (enumerator == nullptr || out == nullptr) {
    return Status::InvalidArgument;
  }
  out->clear();
  ComPtr<IMMDeviceCollection> collection;
  if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE,
                                            collection.GetAddressOf())) ||
      collection == nullptr) {
    return Status::Internal;
  }
  UINT count = 0;
  if (FAILED(collection->GetCount(&count))) {
    return Status::Internal;
  }
  for (UINT index = 0; index < count; ++index) {
    ComPtr<IMMDevice> device;
    if (FAILED(collection->Item(index, device.GetAddressOf())) || device == nullptr) {
      continue;
    }
    out->push_back(device);
  }
  return Status::Ok;
}

std::string FriendlyName(IMMDevice* device) {
  if (device == nullptr) {
    return std::string();
  }
  ComPtr<IPropertyStore> store;
  if (FAILED(device->OpenPropertyStore(STGM_READ, store.GetAddressOf())) || store == nullptr) {
    return std::string();
  }
  PROPVARIANT value;
  ::PropVariantInit(&value);
  std::string name;
  if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR &&
      value.pwszVal != nullptr) {
    name = win::Utf8FromWide(value.pwszVal);
  }
  ::PropVariantClear(&value);
  return name;
}

// 端点原始 id（`{0.0.1.00000000}.{...}`）：通知回调里拿到的也是这一份，比较设备
// 是否就是当前在采的那台必须用原始串（摘要只用于对外标识）。
std::wstring RawEndpointId(IMMDevice* device) {
  if (device == nullptr) {
    return std::wstring();
  }
  LPWSTR raw_id = nullptr;
  if (FAILED(device->GetId(&raw_id)) || raw_id == nullptr) {
    return std::wstring();
  }
  std::wstring id(raw_id);
  ::CoTaskMemFree(raw_id);
  return id;
}

// 端点 id（`{0.0.1.00000000}.{...}`）→ 稳定短 id，与摄像头的 camera_id 同一套摘要。
std::string EndpointId(IMMDevice* device) {
  const std::wstring raw_id = RawEndpointId(device);
  return raw_id.empty() ? std::string() : win::HandleDigest(raw_id.c_str());
}

// 默认设备跟随（PR-2 复核 medium 1）：空 id 请求 = 跟随该类型的系统默认。只解析一次
// 具体设备会丢掉这层语义 —— Windows 切默认扬声器后旧端点仍在，继续采旧端点就是静音。
// 通知客户端与后端共享一份状态：回调可能在后端 Stop() 之后才落地，shared_ptr 保证
// 它只碰状态、不碰已释放的 backend。
struct EndpointNotifyState {
  std::mutex mutex;
  std::wstring device_id;
  EDataFlow flow{eCapture};
  bool follow_default{false};
  std::atomic<bool> default_changed{false};
  std::atomic<bool> lost{false};
};

class EndpointNotifyClient final : public IMMNotificationClient {
 public:
  explicit EndpointNotifyClient(std::shared_ptr<EndpointNotifyState> state)
      : state_(std::move(state)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    if (out == nullptr) {
      return E_POINTER;
    }
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
      *out = static_cast<IMMNotificationClient*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG left = --refs_;
    if (left == 0) {
      delete this;
    }
    return left;
  }

  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR device_id, DWORD new_state) override {
    if (new_state != DEVICE_STATE_ACTIVE) {
      MarkGone(device_id);
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR device_id) override {
    MarkGone(device_id);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role,
                                                   LPCWSTR new_device_id) override {
    // 只认 eConsole：Start 里 GetDefaultAudioEndpoint 用的就是这个角色。
    if (role != eConsole) {
      return S_OK;
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->follow_default && flow == state_->flow &&
        (new_device_id == nullptr || state_->device_id != new_device_id)) {
      state_->default_changed.store(true);
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override {
    return S_OK;
  }

 private:
  void MarkGone(LPCWSTR device_id) {
    if (device_id == nullptr) {
      return;
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (!state_->device_id.empty() && state_->device_id == device_id) {
      state_->lost.store(true);
    }
  }

  std::atomic<ULONG> refs_{1};
  std::shared_ptr<EndpointNotifyState> state_;
};

// 按 digest 找端点（在 flow 那一类里找）。指定了设备就**只**开那一台：退回默认设备等于
// 把"你在跟谁说话/听哪个扬声器"这件事悄悄改了。
ComPtr<IMMDevice> FindByAudioId(IMMDeviceEnumerator* enumerator, const std::string& audio_id,
                                EDataFlow flow) {
  EndpointList devices;
  if (!IsOk(CollectEndpoints(enumerator, flow, &devices))) {
    return nullptr;
  }
  for (const ComPtr<IMMDevice>& device : devices) {
    if (EndpointId(device.Get()) == audio_id) {
      return device;
    }
  }
  return nullptr;
}

class WasapiCaptureBackend final : public AudioCaptureBackend {
 public:
  WasapiCaptureBackend() = default;
  ~WasapiCaptureBackend() override { (void)Stop(); }

  WasapiCaptureBackend(const WasapiCaptureBackend&) = delete;
  WasapiCaptureBackend& operator=(const WasapiCaptureBackend&) = delete;

  Status Enumerate(std::vector<AudioDeviceInfo>* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    out->clear();
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (!IsOk(mf_detail::CreateEndpointEnumerator(&enumerator))) {
      return Status::Internal;
    }
    // 两类端点一起报（PR-2，NYCD-433）：麦克风（Capture）+ 扬声器（Render，loopback
    // 的源）。is_default 按「本类型默认」标记——主控端列表按 endpoint 分组后，
    // 每组里各有一个默认项。
    const EDataFlow flows[2] = {eCapture, eRender};
    for (const EDataFlow flow : flows) {
      ComPtr<IMMDevice> default_device;
      (void)enumerator->GetDefaultAudioEndpoint(flow, eConsole, default_device.GetAddressOf());
      const std::string default_id = EndpointId(default_device.Get());
      EndpointList devices;
      const Status collected = CollectEndpoints(enumerator.Get(), flow, &devices);
      if (!IsOk(collected)) {
        return collected;
      }
      for (const ComPtr<IMMDevice>& device : devices) {
        AudioDeviceInfo info{};
        info.audio_id = EndpointId(device.Get());
        info.name = FriendlyName(device.Get());
        info.is_default = !default_id.empty() && default_id == info.audio_id;
        info.endpoint =
            flow == eCapture ? AudioEndpoint::Capture : AudioEndpoint::Render;
        out->push_back(std::move(info));
      }
    }
    return Status::Ok;
  }

  Status Start(const AudioCaptureRequest& request, std::uint16_t* actual_sample_rate,
               std::uint8_t* actual_channels, AudioStartOutcome* outcome) override {
    if (!BeginAudioStart(actual_sample_rate, actual_channels, outcome)) {
      return Status::InvalidArgument;
    }
    // Render 端点 = loopback：采的是扬声器正在播放的那份混音（任务 B PR-2）。
    const bool loopback = request.endpoint == AudioEndpoint::Render;
    (void)Stop();
    lost_.store(false);

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (!IsOk(mf_detail::CreateEndpointEnumerator(&enumerator))) {
      return Status::Internal;
    }
    const EDataFlow flow = loopback ? eRender : eCapture;
    ComPtr<IMMDevice> device;
    if (!request.follow_default && !request.audio_id.empty()) {
      device = FindByAudioId(enumerator.Get(), request.audio_id, flow);
      if (device == nullptr) {
        *outcome = AudioStartOutcome::NoDevice;
        return Status::Ok;
      }
    } else {
      const HRESULT hr = enumerator->GetDefaultAudioEndpoint(flow, eConsole, device.GetAddressOf());
      if (hr == E_NOTFOUND || device == nullptr) {
        *outcome = AudioStartOutcome::NoDevice;
        return Status::Ok;
      }
      if (FAILED(hr)) {
        return Status::Internal;
      }
    }
    ComPtr<IAudioClient> client;
    HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void**>(client.GetAddressOf()));
    if (hr == E_ACCESSDENIED) {
      // 系统隐私设置禁止访问麦克风（与 --allow-audio 是两件事）。
      *outcome = AudioStartOutcome::Denied;
      return Status::Ok;
    }
    if (FAILED(hr) || client == nullptr) {
      return Status::Internal;
    }

    WAVEFORMATEX format = mf_detail::MakePcmWaveFormat(kAudioChannels, kAudioSampleRate);
    // AUTOCONVERTPCM：允许我们请求与设备混音格式不同的格式，由音频引擎转换。
    // 没有它，44.1k/立体声的设备会直接 Initialize 失败（AUDCLNT_E_UNSUPPORTED_FORMAT）。
    // 事件驱动只有 capture 一路用得着：loopback 流**不支持**事件（引擎不为它发事件），
    // 采集线程改按 kLoopbackPollMs 轮询。
    DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (loopback) {
      flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
    } else {
      flags |= AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    }
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kEngineBufferDuration, 0, &format,
                            nullptr);
    if (hr == AUDCLNT_E_DEVICE_IN_USE || hr == AUDCLNT_E_EXCLUSIVE_MODE_ONLY) {
      *outcome = AudioStartOutcome::Busy;
      return Status::Ok;
    }
    if (hr == E_ACCESSDENIED) {
      *outcome = AudioStartOutcome::Denied;
      return Status::Ok;
    }
    if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
      *outcome = AudioStartOutcome::NoDevice;
      return Status::Ok;
    }
    if (FAILED(hr)) {
      return Status::Internal;
    }

    ComPtr<IAudioCaptureClient> capture;
    hr = client->GetService(__uuidof(IAudioCaptureClient),
                            reinterpret_cast<void**>(capture.GetAddressOf()));
    if (FAILED(hr) || capture == nullptr) {
      return Status::Internal;
    }

    stop_event_ = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    wake_event_ = nullptr;
    if (!loopback) {
      wake_event_ = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    if (stop_event_ == nullptr || (!loopback && wake_event_ == nullptr)) {
      (void)Stop();
      return Status::Internal;
    }
    if (!loopback && FAILED(client->SetEventHandle(wake_event_))) {
      (void)Stop();
      return Status::Internal;
    }
    hr = client->Start();
    if (FAILED(hr)) {
      *outcome = hr == AUDCLNT_E_DEVICE_INVALIDATED ? AudioStartOutcome::NoDevice
                                                    : AudioStartOutcome::Failed;
      (void)Stop();
      return Status::Internal;
    }
    if (request.follow_default) {
      notify_state_ = std::make_shared<EndpointNotifyState>();
      notify_state_->flow = flow;
      notify_state_->follow_default = true;
      notify_state_->device_id = RawEndpointId(device.Get());
      ComPtr<IMMNotificationClient> endpoint_client;
      endpoint_client.Attach(new EndpointNotifyClient(notify_state_));
      if (SUCCEEDED(enumerator->RegisterEndpointNotificationCallback(endpoint_client.Get()))) {
        notify_client_ = endpoint_client;
        notify_enumerator_ = enumerator;
      } else {
        // 注册失败不拖垮起流：退回「不跟随默认」的旧行为，但留一行可查。
        std::fprintf(stderr, "audio_wasapi notify_register failed\n");
        notify_state_.reset();
      }
    }

    client_ = client;
    capture_ = capture;
    ring_.Reset(kRingCapacityFrames);
    running_.store(true);
    thread_ = std::thread([this, loopback]() {
      if (loopback) {
        CaptureLoopPoll();
      } else {
        CaptureLoop();
      }
    });
    *actual_sample_rate = kAudioSampleRate;
    *actual_channels = kAudioChannels;
    *outcome = AudioStartOutcome::Started;
    return Status::Ok;
  }

  Status Acquire(PcmBlock* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    if (!running_.load()) {
      return Status::NotFound;
    }
    if (!ring_.Take(kAudioBlockFrames, &block_)) {
      return Status::NotFound;  // 这一拍还没攒够一块：不是错误
    }
    out->data = block_.data();
    out->frames = kAudioBlockFrames;
    out->timestamp_us = 0;  // 时间戳由会话层按块序号折算，见 host_runner 的 audio_first_pts
    return Status::Ok;
  }

  bool TakeDeviceLost() override {
    const bool notify_lost = notify_state_ != nullptr && notify_state_->lost.exchange(false);
    return lost_.exchange(false) || notify_lost;
  }

  bool TakeDefaultChanged() override {
    return notify_state_ != nullptr && notify_state_->default_changed.exchange(false);
  }

  Status Stop() override {
    running_.store(false);
    if (stop_event_ != nullptr) {
      ::SetEvent(stop_event_);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
    if (notify_enumerator_ != nullptr && notify_client_ != nullptr) {
      (void)notify_enumerator_->UnregisterEndpointNotificationCallback(notify_client_.Get());
    }
    notify_client_.Reset();
    notify_enumerator_.Reset();
    notify_state_.reset();
    if (client_ != nullptr) {
      (void)client_->Stop();
      client_.Reset();
    }
    capture_.Reset();
    if (stop_event_ != nullptr) {
      ::CloseHandle(stop_event_);
      stop_event_ = nullptr;
    }
    if (wake_event_ != nullptr) {
      ::CloseHandle(wake_event_);
      wake_event_ = nullptr;
    }
    ring_.Reset(0);
    return Status::Ok;
  }

  bool running() const override { return running_.load(); }

 private:
  void CaptureLoop() {
    // 采集线程自己的 COM 单元：IAudioCaptureClient 是 COM 对象，不初始化就是
    // RPC_E_WRONG_THREAD / CO_E_NOTINITIALIZED。
    const HRESULT co = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const HANDLE waits[2] = {stop_event_, wake_event_};
    // 等待本身出错（句柄失效等）也按"设备没了"处理 —— 静默继续等于让用户对着一个
    // 永远不出声的麦克风，所以这里把设备丢失标记交给共用骨架。
    bool wait_failed = false;
    mf_detail::RunAudioLoop(&running_, waits, &wait_failed, [this]() { return DrainPackets(); });
    if (wait_failed) {
      lost_.store(true);
    }
    if (SUCCEEDED(co)) {
      ::CoUninitialize();
    }
  }

  // loopback 采集线程：引擎不为 loopback 流发事件，只能按 kLoopbackPollMs 轮询。
  // 其余纪律（COM 单元、等待出错按设备没了）与事件版同一条口径。
  void CaptureLoopPoll() {
    const HRESULT co = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
      const DWORD waited = ::WaitForSingleObject(stop_event_, kLoopbackPollMs);
      if (!running_.load() || waited == WAIT_OBJECT_0) {
        break;
      }
      if (waited != WAIT_TIMEOUT) {
        lost_.store(true);
        break;
      }
      if (!DrainPackets()) {
        break;
      }
    }
    if (SUCCEEDED(co)) {
      ::CoUninitialize();
    }
  }

  // 把引擎这一轮交出的所有帧搬进环形缓冲。返回 false = 设备没了（线程应退出）。
  bool DrainPackets() {
    if (capture_ == nullptr) {
      return false;
    }
    UINT32 packet_frames = 0;
    HRESULT hr = capture_->GetNextPacketSize(&packet_frames);
    while (SUCCEEDED(hr) && packet_frames != 0) {
      BYTE* data = nullptr;
      UINT32 frames = 0;
      DWORD status = 0;
      hr = capture_->GetBuffer(&data, &frames, &status, nullptr, nullptr);
      if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
        lost_.store(true);
        return false;
      }
      if (FAILED(hr)) {
        return true;  // 这一轮读失败但设备还在：下一轮再试
      }
      if (frames != 0) {
        // AUDCLNT_BUFFERFLAGS_SILENT 时引擎不填数据：那一块本来就该是静音，
        // 用零填（而不是搬一段脏内存）。
        const bool silent = (status & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr;
        if (silent) {
          silent_block_.assign(static_cast<std::size_t>(frames) * kAudioChannels, 0);
          ring_.Push(silent_block_.data(), silent_block_.size());
        } else {
          ring_.Push(reinterpret_cast<const std::int16_t*>(data),
                     static_cast<std::size_t>(frames) * kAudioChannels);
        }
      }
      hr = capture_->ReleaseBuffer(frames);
      if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
        lost_.store(true);
        return false;
      }
      if (FAILED(hr)) {
        return true;
      }
      hr = capture_->GetNextPacketSize(&packet_frames);
    }
    if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
      lost_.store(true);
      return false;
    }
    return true;
  }

  ComPtr<IAudioClient> client_;
  ComPtr<IAudioCaptureClient> capture_;
  std::shared_ptr<EndpointNotifyState> notify_state_;
  ComPtr<IMMDeviceEnumerator> notify_enumerator_;
  ComPtr<IMMNotificationClient> notify_client_;
  HANDLE stop_event_{nullptr};
  HANDLE wake_event_{nullptr};
  std::thread thread_;
  std::atomic<bool> running_{false};
  std::atomic<bool> lost_{false};
  AudioPcmRing ring_;
  std::vector<std::int16_t> block_;
  std::vector<std::int16_t> silent_block_;
};

}  // namespace

Status CreateAudioCaptureBackend(AudioCaptureBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  // 与摄像头一致：本机没有麦克风时返回 Ok + nullptr（= "这台机器没有麦克风"），
  // 平台压根没实现才返回 NotSupported。本文件是实现了的，所以只可能前者。
  if (!IsOk(mf_detail::EnsureCom())) {
    std::fprintf(stderr, "audio_backend platform=windows supported=0 reason=com_init_failed\n");
    return Status::Internal;
  }
  ComPtr<IMMDeviceEnumerator> enumerator;
  if (!IsOk(mf_detail::CreateEndpointEnumerator(&enumerator))) {
    std::fprintf(stderr, "audio_backend platform=windows supported=0 reason=mmdevice_unavailable\n");
    return Status::NotSupported;
  }
  // 两类端点都算数（PR-2）：只有扬声器的机器（无麦克风/隐私关）也能做 loopback。
  EndpointList capture_devices;
  EndpointList render_devices;
  const Status capture_ok = CollectEndpoints(enumerator.Get(), eCapture, &capture_devices);
  const Status render_ok = CollectEndpoints(enumerator.Get(), eRender, &render_devices);
  if ((!IsOk(capture_ok) && !IsOk(render_ok)) ||
      (capture_devices.empty() && render_devices.empty())) {
    std::fprintf(stdout, "audio_backend platform=windows supported=1 devices=0\n");
    std::fflush(stdout);
    return Status::Ok;
  }
  *out = new WasapiCaptureBackend();
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
