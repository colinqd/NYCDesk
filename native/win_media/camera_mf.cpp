// Windows 摄像头采集：Media Foundation SourceReader（schema_rev 21）。
//
// 为什么用 SourceReader 而不是自己拼 IMFSourceReader/拓扑：SourceReader 是 MF 对「一个
// 采集设备 → 一串样本」的标准封装，格式协商、时间戳与流控都在里面；自己拼拓扑就要自己
// 处理选流、解码 MJPG、时间戳对齐，那是另一件工作，且没有任何协议收益。
//
// 为什么采集在**独立线程**里跑：
//   会话主循环一拍要同时照看桌面捕获、输入、通道。ReadSample 在没有新样本时会阻塞到下一帧
//   （15fps 下最长 66ms），把它放进主循环就等于让桌面流按摄像头帧率排队 —— 正是
//   「摄像头优先级必须低于桌面」这条要求要禁止的事。线程只负责「把最新样本搬进一个槽」，
//   主循环用 Acquire 取走；取不到就是 NotFound（不是错误），一拍都不等。
//
// 输出格式固定 BGRA8（MF 的 RGB32 在小端内存里就是 B,G,R,X）：VideoEncoder 的输入契约是
// BGRA8，让摄像头输出 NV12 就要给编码器加第二条输入路径，而那条路径只有摄像头会用。
// MF 的格式转换由 SourceReader 的 advanced video processing 完成（SetCurrentMediaType 请求
// RGB32，驱动只给 NV12/YUY2/MJPG 时由 MF 转）。
//
// 平台层边界：本文件只调 OS API，不出现协议枚举 / 错误码字符串。拒绝（系统隐私开关）、
// 被占用、无设备这三种结果通过 CameraStartOutcome 交给会话层翻译。

// windows.h / MF 头的包含顺序与宏（WIN32_LEAN_AND_MEAN / NOMINMAX）由 mf_common.hpp 统一负责：
// 这里再抄一份 preamble，两份迟早会在某次头文件顺序调整后打架（而且它本来就是一个重复块）。

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "mf_common.hpp"

// 宽字符串转与句柄摘要在这里（Utf8FromWide / HandleDigest）：与 OS 句柄打交道的代码
// 只应有一份。
#include "win_internal.hpp"
// SourceReader 的头（IMFSourceReader / MF_SOURCE_READER_*）不在 mf_common 里：
// 编码器/解码器用的是 MFT 接口，只有摄像头采集需要它。
#include <mfreadwrite.h>
#include "nycdesk/media/camera.hpp"

namespace nycdesk {
namespace media {
namespace {

using mf_detail::ComPtr;

std::uint64_t SteadyUs() {
  using namespace std::chrono;
  return static_cast<std::uint64_t>(
      duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

// 硬件遮挡信号（schema_rev 37，NYCD-446）：Media Foundation 的
// MFCreateCameraOcclusionStateMonitor 直接挂在已激活的摄像头上，给出与 WinRT
// CameraOcclusionInfo 同一份硬件状态（隐私开关/合盖）。为什么不用 WinRT
// CameraOcclusionInfo：它只能经 MediaCapture 拿到，而 MediaCapture 在摄像头已被
// MF SourceReader 占用时只能以 SharedReadOnly 初始化，实测该模式下 GetState()
// 恒返回 IsOccluded=false（独占模式又拿不到设备）；MF 监视器没有这个问题。
// 为什么动态加载：该导出在 mfsensorgroup.dll，Win10 1809 没有它；静态链接会让
// 老系统直接起不来。找不到就返回不可用，由像素统计回退。
class OcclusionMonitor final : public IMFCameraOcclusionStateReportCallback {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (ppv == nullptr) {
      return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == IID_IMFCameraOcclusionStateReportCallback) {
      *ppv = this;
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  // 成员对象：生命周期由 MfCameraBackend 持有，Stop() 先停监视器再析构；不 delete this。
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE OnOcclusionStateReport(
      IMFCameraOcclusionStateReport* report) override {
    DWORD state = 0;
    if (report != nullptr && SUCCEEDED(report->GetOcclusionState(&state))) {
      state_.store(state);
    }
    return S_OK;
  }
  bool Start(const std::wstring& symbolic_link) {
    module_ = ::LoadLibraryW(L"mfsensorgroup.dll");
    if (module_ == nullptr) {
      return false;
    }
    using CreateFn = HRESULT(WINAPI*)(LPCWSTR, IMFCameraOcclusionStateReportCallback*,
                                      IMFCameraOcclusionStateMonitor**);
    const auto create = reinterpret_cast<CreateFn>(
        ::GetProcAddress(module_, "MFCreateCameraOcclusionStateMonitor"));
    if (create == nullptr ||
        FAILED(create(symbolic_link.c_str(), this, monitor_.GetAddressOf())) ||
        monitor_ == nullptr || FAILED(monitor_->Start())) {
      Stop();
      return false;
    }
    available_.store(true);
    return true;
  }
  void Stop() {
    if (monitor_ != nullptr) {
      (void)monitor_->Stop();
      monitor_.Reset();
    }
    if (module_ != nullptr) {
      ::FreeLibrary(module_);
      module_ = nullptr;
    }
    state_.store(0);
    available_.store(false);
  }
  bool available() const { return available_.load(); }
  bool occluded() const { return state_.load() != 0; }

 private:
  std::atomic<bool> available_{false};
  std::atomic<DWORD> state_{0};
  HMODULE module_{nullptr};
  ComPtr<IMFCameraOcclusionStateMonitor> monitor_;
};

class MfCameraBackend final : public CameraBackend {
 public:
  ~MfCameraBackend() override { Stop(); }

  Status Enumerate(std::vector<CameraDeviceInfo>* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    out->clear();
    std::lock_guard<std::mutex> lock(mutex_);
    // 推流期间不重开设备去查格式：部分驱动不允许同一台设备被打开两次，枚举本身就会让
    // 当前会话掉帧甚至失败。缓存留给上层（设备表在会话建立时推一次）。
    if (running_.load()) {
      for (const DeviceEntry& entry : devices_) {
        out->push_back(entry.info);
      }
      return Status::Ok;
    }
    const Status refreshed = RefreshDevicesLocked(true);
    if (!IsOk(refreshed)) {
      return refreshed;
    }
    for (const DeviceEntry& entry : devices_) {
      out->push_back(entry.info);
    }
    return Status::Ok;
  }

  Status Start(const CameraRequest& request, CameraFormatInfo* actual,
               CameraStartOutcome* outcome) override {
    if (actual == nullptr || outcome == nullptr) {
      return Status::InvalidArgument;
    }
    *outcome = CameraStartOutcome::Failed;
    if (running_.load()) {
      return Status::InvalidArgument;
    }
    const Status mf = mf_detail::AcquireMf();
    if (!IsOk(mf)) {
      return mf;
    }
    Status result = Status::Internal;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      result = OpenLocked(request, actual, outcome);
    }
    if (!IsOk(result)) {
      mf_detail::ReleaseMf();
      return result;
    }
    stop_.store(false);
    running_.store(true);
    thread_ = std::thread([this]() { ReadLoop(); });
    return Status::Ok;
  }

  Status Acquire(FrameBuffer* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    std::lock_guard<std::mutex> lock(frame_mutex_);
    if (!running_.load() || latest_seq_ == taken_seq_ || latest_.empty()) {
      return Status::NotFound;
    }
    // 拷一份给调用方：latest_ 归采集线程写，而调用方要拿着指针去编码。拷贝成本
    // （640x480 一帧 1.2MB）远小于一次同步错误的代价。
    copy_ = latest_;
    taken_seq_ = latest_seq_;
    *out = MakeCameraFrameBuffer(copy_.data(), copy_.size(), latest_width_, latest_height_,
                                 latest_stride_, latest_ts_us_);
    return Status::Ok;
  }

  void Release(FrameBuffer* frame) override {
    if (frame != nullptr) {
      frame->data = nullptr;
      frame->size = 0;
    }
  }

  Status Stop() override {
    stop_.store(true);
    if (thread_.joinable()) {
      thread_.join();  // 阻塞在 ReadSample 的线程最多再等一帧（15fps = 66ms）
    }
    occlusion_.Stop();
    running_.store(false);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (reader_ != nullptr) {
        reader_.Reset();
        mf_detail::ReleaseMf();
      }
    }
    {
      std::lock_guard<std::mutex> lock(frame_mutex_);
      latest_.clear();
      copy_.clear();
      latest_seq_ = 0;
      taken_seq_ = 0;
    }
    return Status::Ok;
  }

  bool running() const override { return running_.load(); }

  bool HardwareOcclusion(bool* occluded) const override {
    if (occluded != nullptr) {
      *occluded = false;
    }
    if (!occlusion_.available()) {
      return false;
    }
    if (occluded != nullptr) {
      *occluded = occlusion_.occluded();
    }
    return true;
  }

 private:
  struct DeviceEntry {
    ComPtr<IMFActivate> activate;
    CameraDeviceInfo info;
    std::wstring symbolic_link;
  };

  Status RefreshDevicesLocked(bool probe_formats) {
    devices_.clear();
    ComPtr<IMFAttributes> attributes;
    HRESULT hr = ::MFCreateAttributes(attributes.GetAddressOf(), 1);
    if (FAILED(hr)) {
      return mf_detail::FromHr(hr);
    }
    hr = attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                             MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (FAILED(hr)) {
      return mf_detail::FromHr(hr);
    }
    IMFActivate** activations = nullptr;
    UINT32 count = 0;
    hr = ::MFEnumDeviceSources(attributes.Get(), &activations, &count);
    if (FAILED(hr)) {
      return mf_detail::FromHr(hr);
    }
    for (UINT32 index = 0; activations != nullptr && index < count; ++index) {
      IMFActivate* activation = activations[index];
      if (activation == nullptr) {
        continue;
      }
      DeviceEntry entry;
      entry.activate.Attach(activation);
      wchar_t* link = nullptr;
      UINT32 link_len = 0;
      if (SUCCEEDED(activation->GetAllocatedString(
              MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &link, &link_len)) &&
          link != nullptr) {
        entry.info.camera_id = win::HandleDigest(link);
        entry.symbolic_link = link;
        ::CoTaskMemFree(link);
      }
      wchar_t* name = nullptr;
      UINT32 name_len = 0;
      if (SUCCEEDED(activation->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name,
                                                   &name_len)) &&
          name != nullptr) {
        entry.info.name = win::Utf8FromWide(name);
        ::CoTaskMemFree(name);
      }
      if (entry.info.camera_id.empty()) {
        continue;
      }
      // 起流路径不探测格式：探测会逐个打开设备再关掉，部分驱动在「刚关又开」时
      // 直接给 E_INVALIDARG（0x80070057），而这条路径紧接着就是要打开它。
      if (probe_formats) {
        entry.info.formats = ProbeFormats(activation);
      }
      devices_.push_back(std::move(entry));
    }
    ::CoTaskMemFree(activations);
    return Status::Ok;
  }

  // 设备格式表：打开一个 SourceReader 读原生媒体类型。打不开就返回空表 ——
  // 空表在协议里的语义是「按默认格式」，不是错误（被占用的设备也要能被列出来）。
  static std::vector<CameraFormatInfo> ProbeFormats(IMFActivate* activation) {
    std::vector<CameraFormatInfo> formats;
    ComPtr<IMFMediaSource> source;
    if (FAILED(activation->ActivateObject(IID_PPV_ARGS(source.GetAddressOf()))) ||
        source == nullptr) {
      return formats;
    }
    ComPtr<IMFAttributes> attributes;
    ComPtr<IMFSourceReader> reader;
    if (SUCCEEDED(::MFCreateAttributes(attributes.GetAddressOf(), 1)) &&
        SUCCEEDED(attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE)) &&
        SUCCEEDED(::MFCreateSourceReaderFromMediaSource(source.Get(), attributes.Get(),
                                                       reader.GetAddressOf()))) {
      for (DWORD index = 0; index < 32 && formats.size() < 24; ++index) {
        ComPtr<IMFMediaType> type;
        const HRESULT hr =
            reader->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), index,
                                       type.GetAddressOf());
        if (hr == MF_E_NO_MORE_TYPES || FAILED(hr)) {
          break;
        }
        GUID subtype{};
        if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype))) {
          continue;
        }
        UINT32 width = 0;
        UINT32 height = 0;
        if (FAILED(::MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height))) {
          continue;
        }
        UINT32 fps_num = 0;
        UINT32 fps_den = 0;
        if (FAILED(::MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &fps_num, &fps_den)) ||
            fps_den == 0) {
          fps_num = 30;
          fps_den = 1;
        }
        CameraFormatInfo format{};
        format.width = static_cast<std::uint16_t>(std::min<UINT32>(width & ~1u, 3840u));
        format.height = static_cast<std::uint16_t>(std::min<UINT32>(height & ~1u, 2160u));
        const UINT32 fps = fps_num / fps_den;
        format.max_fps = static_cast<std::uint16_t>(std::max<UINT32>(1, std::min<UINT32>(fps, 120)));
        if (format.width == 0 || format.height == 0) {
          continue;
        }
        const auto same = std::find_if(
            formats.begin(), formats.end(), [&format](const CameraFormatInfo& item) {
              return item.width == format.width && item.height == format.height;
            });
        if (same == formats.end()) {
          formats.push_back(format);
        } else if (same->max_fps < format.max_fps) {
          same->max_fps = format.max_fps;
        }
      }
    }
    reader.Reset();
    // **不要**在这里 ShutdownObject：它会把 activation 作废，随后 OpenLocked 用同一个
    // activation 建 SourceReader 会拿到 E_INVALIDARG（0x80070057），现象是「枚举得出设备，
    // 一开流就 CAPTURE_FAILED」。释放 source/reader 已经会让设备关闭。
    return formats;
  }

  Status OpenLocked(const CameraRequest& request, CameraFormatInfo* actual,
                    CameraStartOutcome* outcome) {
    const Status refreshed = RefreshDevicesLocked(false);
    if (!IsOk(refreshed)) {
      return refreshed;
    }
    if (devices_.empty()) {
      *outcome = CameraStartOutcome::NoDevice;
      return Status::NotFound;
    }
    const DeviceEntry* chosen = &devices_.front();
    if (!request.camera_id.empty()) {
      const auto match = std::find_if(devices_.begin(), devices_.end(),
                                      [&request](const DeviceEntry& entry) {
                                        return entry.info.camera_id == request.camera_id;
                                      });
      if (match == devices_.end()) {
        *outcome = CameraStartOutcome::NoDevice;
        return Status::NotFound;
      }
      chosen = &*match;
    }

    ComPtr<IMFAttributes> attributes;
    HRESULT hr = ::MFCreateAttributes(attributes.GetAddressOf(), 2);
    if (FAILED(hr)) {
      return mf_detail::FromHr(hr);
    }
    // advanced video processing：驱动只给 NV12/YUY2/MJPG 时由 MF 转成 RGB32。
    // 不开它是「部分摄像头能出、部分摄像头 SetCurrentMediaType 直接失败」的来源。
    // 只开 advanced video processing（Win8+）。**不要**同时设老的
    // MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING：二者同设时本机（Windows 11 / 26100 SDK）
    // 的 MFCreateSourceReaderFromMediaSource 直接返回 E_INVALIDARG(0x80070057)，
    // 现象是「枚举得出设备、一开流就 CAPTURE_FAILED」——这条代价是实测出来的。
    (void)attributes->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    // activation 是 IMFActivate，SourceReader 要的是 IMFMediaSource：先激活一次。
    ComPtr<IMFMediaSource> source;
    hr = chosen->activate->ActivateObject(IID_PPV_ARGS(source.GetAddressOf()));
    if (FAILED(hr) || source == nullptr) {
      NoteStageFailure("activate", hr);
      *outcome = MapStartFailure(hr);
      return mf_detail::FromHr(hr);
    }
    hr = ::MFCreateSourceReaderFromMediaSource(source.Get(), attributes.Get(),
                                               reader_.ReleaseAndGetAddressOf());
    if (FAILED(hr)) {
      NoteStageFailure("create_reader", hr);
      reader_.Reset();
      *outcome = MapStartFailure(hr);
      return mf_detail::FromHr(hr);
    }
    (void)reader_->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);

    // 媒体类型构造走 mf_common 的 MakeVideoType：编码器/解码器与采集三处必须是同一份
    // （major/subtype/interlace + frame size/rate + PAR），各写一遍迟早漏掉一项。
    ComPtr<IMFMediaType> type;
    const Status type_status = mf_detail::MakeVideoType(MFVideoFormat_RGB32, request.width,
                                                        request.height, request.fps, &type);
    if (!IsOk(type_status)) {
      reader_.Reset();
      *outcome = CameraStartOutcome::Failed;
      return type_status;
    }
    hr = reader_->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr,
                                      type.Get());
    if (FAILED(hr)) {
      NoteStageFailure("set_media_type", hr);
      reader_.Reset();
      *outcome = MapStartFailure(hr);
      return mf_detail::FromHr(hr);
    }
    // 摄像头已激活：挂上硬件遮挡监视器（不可用则静默跳过，像素回退接管）。
    (void)occlusion_.Start(chosen->symbolic_link);

    ComPtr<IMFMediaType> current;
    UINT32 width = request.width;
    UINT32 height = request.height;
    UINT32 fps_num = request.fps;
    UINT32 fps_den = 1;
    if (SUCCEEDED(reader_->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                                               current.GetAddressOf())) &&
        current != nullptr) {
      UINT32 current_width = 0;
      UINT32 current_height = 0;
      if (SUCCEEDED(::MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &current_width,
                                         &current_height))) {
        width = current_width;
        height = current_height;
      }
      UINT32 current_num = 0;
      UINT32 current_den = 0;
      if (SUCCEEDED(::MFGetAttributeRatio(current.Get(), MF_MT_FRAME_RATE, &current_num,
                                          &current_den)) &&
          current_den != 0 && current_num != 0) {
        fps_num = current_num;
        fps_den = current_den;
      }
    }
    actual->width = static_cast<std::uint16_t>(std::min<UINT32>(width & ~1u, 3840u));
    actual->height = static_cast<std::uint16_t>(std::min<UINT32>(height & ~1u, 2160u));
    const UINT32 fps = std::max<UINT32>(1, fps_num / std::max<UINT32>(1, fps_den));
    actual->max_fps = static_cast<std::uint16_t>(std::min<UINT32>(fps, 120));
    negotiated_width_ = actual->width;
    negotiated_height_ = actual->height;
    *outcome = CameraStartOutcome::Started;
    return Status::Ok;
  }

  // 起流失败的原始 HRESULT 必须留一行：CAMERA_BUSY / CAPTURE_FAILED 是给用户的**处置**，
  // 而排查驱动/格式协商要看的是原始码（同一句"起不来"在 0x80070005 与 0xC00D36B4 下
  // 是两个完全不同的世界）。一行/次会话，不吵。
  static void NoteStageFailure(const char* stage, HRESULT hr) {
    std::fprintf(stderr, "camera: start failed stage=%s hr=0x%08lX", stage,
                 static_cast<unsigned long>(hr));
  }

  // 起流失败的归类只回答「用户该做什么」：隐私开关（去开系统设置）、被占用（关掉别的程序）、
  // 其余（看日志）。映射错了的代价是把一个能自己解决的事说成"不可用"。
  static CameraStartOutcome MapStartFailure(HRESULT hr) {
    if (hr == E_ACCESSDENIED || hr == static_cast<HRESULT>(0x80070005L)) {
      return CameraStartOutcome::Denied;  // Windows 相机隐私开关
    }
    if (hr == MF_E_HW_MFT_FAILED_START_STREAMING || hr == MF_E_ATTRIBUTENOTFOUND ||
        hr == MF_E_NOT_FOUND) {
      return CameraStartOutcome::Busy;
    }
    return CameraStartOutcome::Failed;
  }

  void ReadLoop() {
    while (!stop_.load()) {
      DWORD flags = 0;
      LONGLONG timestamp = 0;
      ComPtr<IMFSample> sample;
      const HRESULT hr = reader_->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr,
                                             &flags, &timestamp, sample.GetAddressOf());
      if (FAILED(hr)) {
        OutputDebugStringA("[nycdesk][camera] ReadSample failed\n");
        break;
      }
      if (sample == nullptr) {
        continue;  // STREAMTICK / 超时：这一拍没有新帧
      }
      // 这里**不**按请求帧率丢帧：节奏由会话层决定（pump_camera 按 effective_fps 取帧），
      // 而后端只保留最新一帧。曾经在这里按 1/fps 丢，设备刚好 15fps 时抖动会让
      // `now - last < 66.6ms` 每隔一帧成立，实测把 15fps 压成 ~7.5fps。
      const std::uint64_t now_us = SteadyUs();
      ComPtr<IMFMediaBuffer> buffer;
      if (FAILED(sample->ConvertToContiguousBuffer(buffer.GetAddressOf())) ||
          buffer == nullptr) {
        continue;
      }
      BYTE* data = nullptr;
      DWORD max_length = 0;
      DWORD length = 0;
      if (FAILED(buffer->Lock(&data, &max_length, &length)) || data == nullptr) {
        continue;
      }
      // 尺寸取**协商结果**（GetCurrentMediaType），不查样本：IMFMediaType 的 FRAME_SIZE
      // 不保证挂在样本上，查不到时会静默退化成一堆错误尺寸的帧。
      const UINT32 width = negotiated_width_;
      const UINT32 height = negotiated_height_;
      if (width == 0 || height == 0) {
        buffer->Unlock();
        continue;
      }
      const std::uint32_t stride = width * 4u;
      const std::size_t needed = static_cast<std::size_t>(stride) * height;
      if (length >= needed) {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        latest_.assign(data, data + needed);
        latest_width_ = static_cast<std::uint16_t>(width & ~1u);
        latest_height_ = static_cast<std::uint16_t>(height & ~1u);
        latest_stride_ = stride;
        latest_ts_us_ = now_us;
        ++latest_seq_;
      }
      buffer->Unlock();
    }
  }

  mutable std::mutex mutex_;  // devices_ / reader_ / MF 引用计数
  OcclusionMonitor occlusion_;
  std::vector<DeviceEntry> devices_;
  ComPtr<IMFSourceReader> reader_;
  std::thread thread_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> running_{false};

  std::mutex frame_mutex_;
  std::vector<std::uint8_t> latest_;
  std::vector<std::uint8_t> copy_;
  std::uint32_t latest_seq_{0};
  std::uint32_t taken_seq_{0};
  std::uint16_t latest_width_{0};
  std::uint16_t latest_height_{0};
  std::uint32_t latest_stride_{0};
  std::uint64_t latest_ts_us_{0};
  // 协商到的输出尺寸（RGB32 每像素 4 字节，stride = width*4）。
  UINT32 negotiated_width_{0};
  UINT32 negotiated_height_{0};
};

}  // namespace

Status CreateCameraBackend(CameraBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  // 没有摄像头**不是**创建失败：后端在这里只是"一台设备都没有"，由枚举结果如实回答。
  // 创建失败只可能是内存/COM 初始化问题。
  const Status com = mf_detail::EnsureCom();
  if (!IsOk(com)) {
    *out = nullptr;
    return com;
  }
  *out = new MfCameraBackend();
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
