// Windows Media Foundation 软件 H.264 编码器实现（P1 决策 D6：软件 MFT，不做硬件编码）。
//
// 实现要点与「为什么这样做」：
//   * 枚举：优先 `MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER`，个别系统返回 0 个时
//     回退 `MFT_ENUM_FLAG_ALL`。同步 MFT 的 ProcessInput/ProcessOutput 不需要事件循环。
//     选型/激活/异步解锁的共用部分在 mf_common.hpp（与解码器同一份，避免两份副本漂移）。
//   * 输入是 NV12（捕获层给 BGRA，转换在 common 的 bgra_to_nv12.cpp），输出是 Annex-B H.264。
//   * 关键帧与 SPS/PPS：SetOutputType 之后读输出类型的 `MF_MT_MPEG_SEQUENCE_HEADER` 并缓存；
//     有些 MFT 在第一次 ProcessOutput 之后才填这个属性，所以每次输出时若尚未缓存会再读一次。
//     输出样本若是 IDR 但自身不含 SPS(7)/PPS(8)，就把缓存的序列头**前置**到包首（Annex-B）；
//     若 MFT 已经带内输出 SPS/PPS（Windows 的 H.264 编码器默认如此），则不重复前置 ——
//     重复 SPS/PPS 虽合法，但会让包变大且干扰上层「关键帧包头部长度」统计。
//     `has_sps_pps` 只根据**最终包内容**扫描得出，不靠猜测。
//   * 动态码率：MF H.264 编码器只在**输出类型**上认 `MF_MT_AVG_BITRATE`，没有可用的
//     「运行中改码率」属性（ICodecAPI 的 CommonMeanBitRate 在该 MFT 上不保证支持），
//     所以 SetTargetBitrate 走「FLUSH → 重设输出类型 → 重新 BEGIN_STREAMING → 请求关键帧」。
//     FLUSH 会丢弃尚未取出的输出，这是改码率的固有代价，调用方应在码率切换点主动取空。
//   * 错误码：所有 HRESULT 都经 FromHr 翻成唯一的 Status 枚举；原始值保存在 last_hresult_，
//     失败时同时写 OutputDebugString，便于用 DbgView 定位（公共 Status 只有 8 个值，
//     不能为了保留 HRESULT 而新造一套错误码）。

#include "mf_common.hpp"

#include <icodecapi.h>
#include <codecapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <deque>
#include <string>
#include <utility>
#include <vector>

#include "nycdesk/media/annexb.hpp"
#include "nycdesk/media/color_convert.hpp"

namespace nycdesk {
namespace media {
namespace {

std::atomic<bool> g_hardware_mft_rejected{false};

// 异步包装的 worker 线程第一次调用 Encode 时进入 MTA（NYCD-506 P1）：MFT 在主线程以
// MTA 创建（mf_detail::EnsureMfStarted），同一公寓的线程可直接调用；不初始化 COM 的线程
// 调 MFT 会拿到 RPC_E_WRONG_THREAD。每个线程只做一次，线程退出由系统回收。
// 同时把编码线程抬到 ABOVE_NORMAL：会话循环现在以 ~400Hz 轮询（高分辨率睡眠），普通
// 优先级下会被主循环抢占，1080p 60fps 的 Encode 延迟从 ~14ms 漂到 ~17ms、错过 16.7ms
// 帧预算；抬一档后实测 p50 13.9ms / p95 17.7ms，video_live 46→56.5fps。
void EnsureThreadCom() {
  thread_local const bool initialized = []() {
    const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr) &&
        ::GetThreadPriority(::GetCurrentThread()) < THREAD_PRIORITY_ABOVE_NORMAL) {
      ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    }
    return SUCCEEDED(hr);
  }();
  (void)initialized;
}

using Microsoft::WRL::ComPtr;

// 进程级一次判定：这台机器上的硬件编码 MFT 是异步的，而本层不实现异步事件模型
// （见 mf_common.hpp 的 ConfigureSyncTransform）。为什么要缓存：NVIDIA MFT 的
// ActivateObject 本身是**6 秒级**（现场 14:59:59.58→15:00:05.62），每场会话都先试一次
// 硬件再回退，等于每次重连都白卡 6 秒。判定是机器级的，不是会话级的。

// ---------------------------------------------------------------------------
// 编码输入落盘（诊断开关，默认关闭）
// ---------------------------------------------------------------------------
// 为什么需要：画面里出现「某个色块顶部若干行颜色被压暗」时，第一个必须回答的问题是
// 「暗条在编码之前就有，还是编码/解码之后才出现」。没有编码前的像素，这件事只能靠猜，
// 而猜错的代价是去改一个根本没坏的模块。落盘的是**编码器真正收到的 NV12**（不是捕获层
// BGRA 的副本），所以它同时是 BgraToNv12 输出的证据。
//
// 为什么用环境变量而不是新接口：冻结契约（nycdesk/media/interfaces.hpp）不该为一次性
// 诊断扩容，env 只对显式设置了它的进程生效，生产路径零依赖。
//   NYCDESK_DUMP_ENCODE_DIR=<目录>   落盘目录（不存在会自动创建）
//   NYCDESK_DUMP_ENCODE_FRAMES=<n>   落盘前 n 次 Encode（默认 1；0 或目录未设 = 关闭）
struct EncodeDump {
  std::wstring directory;
  std::uint32_t frames{0};
};

const EncodeDump& EncodeDumpConfig() {
  static const EncodeDump config = []() {
    EncodeDump dump{};
    // 用 Win32 而不是 _wgetenv：后者在 MSVC /W4 /WX 下被 C4996 判成错误（_CRT_SECURE_NO_WARNINGS
    // 是全局开关，为一个诊断把整个目标的弃用检查关掉不值得）。
    auto read = [](const wchar_t* name) {
      std::wstring value(256, L'\0');
      for (;;) {
        const DWORD length = ::GetEnvironmentVariableW(name, value.data(),
                                                       static_cast<DWORD>(value.size()));
        if (length == 0) {
          return std::wstring();
        }
        if (length < value.size()) {
          value.resize(length);
          return value;
        }
        value.assign(length + 1, L'\0');
      }
    };
    const std::wstring directory = read(L"NYCDESK_DUMP_ENCODE_DIR");
    if (directory.empty()) {
      return dump;
    }
    const std::wstring frames = read(L"NYCDESK_DUMP_ENCODE_FRAMES");
    const unsigned long parsed = frames.empty() ? 1ul : std::wcstoul(frames.c_str(), nullptr, 10);
    if (parsed == 0) {
      return dump;
    }
    dump.directory = directory;
    dump.frames = static_cast<std::uint32_t>(parsed);
    ::CreateDirectoryW(dump.directory.c_str(), nullptr);
    return dump;
  }();
  return config;
}

bool WriteWholeFile(const std::wstring& path, const void* data, std::size_t bytes) {
  HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  bool ok = true;
  std::size_t written = 0;
  while (written < bytes) {
    const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes - written, 1u << 20));
    DWORD batch = 0;
    if (::WriteFile(file, static_cast<const std::uint8_t*>(data) + written, chunk, &batch, nullptr) ==
            FALSE ||
        batch == 0) {
      ok = false;
      break;
    }
    written += batch;
  }
  ::CloseHandle(file);
  return ok;
}

void AppendTextLine(const std::wstring& path, const char* line) {
  HANDLE file = ::CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD written = 0;
  (void)::WriteFile(file, line, static_cast<DWORD>(std::strlen(line)), &written, nullptr);
  ::CloseHandle(file);
}

// 一次 Encode 的输入落两份：NV12（MFT 的入参）与展开后的 BGRA（BgraToNv12 的入参）。
// 两份都要，是因为「编码前就已经是暗色」和「转换把颜色弄暗了」是两个不同的结论。
void DumpEncodeInput(const EncodeDump& dump, std::uint32_t index, const std::uint8_t* bgra,
                     std::uint32_t stride, const std::uint8_t* nv12, std::size_t nv12_bytes,
                     std::uint32_t width, std::uint32_t height, std::uint64_t pts_us) {
  const std::uint32_t even_width = width & ~1u;
  const std::uint32_t even_height = height & ~1u;
  if (even_width == 0 || even_height == 0) {
    return;
  }
  wchar_t name[64] = {};
  std::swprintf(name, 64, L"\\encode-%04u-%ux%u", index, even_width, even_height);
  const std::wstring base = dump.directory + name;

  const std::size_t row_bytes = static_cast<std::size_t>(even_width) * 4u;
  std::vector<std::uint8_t> packed(row_bytes * even_height);
  for (std::uint32_t row = 0; row < even_height; ++row) {
    std::memcpy(packed.data() + static_cast<std::size_t>(row) * row_bytes,
                bgra + static_cast<std::size_t>(row) * stride, row_bytes);
  }
  const bool bgra_ok = WriteWholeFile(base + L".bgra", packed.data(), packed.size());
  const bool nv12_ok = WriteWholeFile(base + L".nv12", nv12, nv12_bytes);

  char line[256] = {};
  std::snprintf(line, sizeof(line), "frame=%u size=%ux%u stride=%u pts_us=%llu bgra=%s nv12=%s\n",
                index, even_width, even_height, stride,
                static_cast<unsigned long long>(pts_us), bgra_ok ? "ok" : "fail",
                nv12_ok ? "ok" : "fail");
  AppendTextLine(dump.directory + L"\\encode-dump.log", line);
}

// 26100 SDK 把 CODECAPI_* 宏展开成 __uuidof(struct ...)（右值 GUID），不能取地址；
// 先按值拷贝到 const GUID，再传给 ICodecAPI 的 `const GUID*` 参数。
const GUID kCodecApiForceKeyFrame = CODECAPI_AVEncVideoForceKeyFrame;
const GUID kCodecApiLowLatency = CODECAPI_AVEncCommonLowLatency;
const GUID kCodecApiBPictureCount = CODECAPI_AVEncMPVDefaultBPictureCount;
const GUID kCodecApiRealTime = CODECAPI_AVEncCommonRealTime;
const GUID kCodecApiGopSize = CODECAPI_AVEncMPVGOPSize;
const GUID kCodecApiRateControlMode = CODECAPI_AVEncCommonRateControlMode;
const GUID kCodecApiMeanBitRate = CODECAPI_AVEncCommonMeanBitRate;
const GUID kCodecApiMaxBitRate = CODECAPI_AVEncCommonMaxBitRate;

// eAVEncCommonRateControlMode 的取值（codecapi.h 里的枚举，写成常量避免跨 SDK 名字差异）。
// 1 = PeakConstrainedVBR：平均码率钉在 mean、峰值不超过 max —— 这正是 EncoderConfig 里
// target/max 两个字段的语义。0 = CBR 是退化选择（网络抖动时画质全押在同一个数上）。
constexpr std::uint32_t kRateControlPeakConstrainedVbr = 1;

// ---------------------------------------------------------------------------
// 编码器实现
// ---------------------------------------------------------------------------
struct PacketStorage {
  std::vector<std::uint8_t> bytes;
  std::uint64_t pts_us{0};
  std::uint32_t frame_id{0};
  bool keyframe{false};
  std::uint8_t nals{0};
  bool has_sps_pps{false};
};

class MfH264Encoder final : public VideoEncoder {
 public:
  MfH264Encoder() = default;
  ~MfH264Encoder() override { Shutdown(); }

  MfH264Encoder(const MfH264Encoder&) = delete;
  MfH264Encoder& operator=(const MfH264Encoder&) = delete;

  Status Configure(const EncoderConfig& config) override;
  Status Encode(ByteSpan bgra, std::uint32_t stride, std::uint64_t pts_us) override;
  Status TakePacket(EncodedPacket* out) override;
  Status SetTargetBitrate(std::uint32_t kbps) override;
  Status RequestKeyframe() override;
  // 品牌真名由编码器自己报：日志里的 encoder= 从 kind 拼出来，不再靠调用方写死
  // "mf_software"（那一份字面量在 Linux 上就是谎话，NYCD-47）。
  EncoderKind kind() const override {
    return hardware_ ? EncoderKind::MfHardware : EncoderKind::MfSoftware;
  }
  EncoderCaps caps() const override;
  void Shutdown() override;

 private:
  Status Open();
  Status OpenTransform(bool hardware);
  Status ApplyTypes();
  Status EnsureInputSample();
  Status ReadSequenceHeader();
  Status ConfigureOutputType(std::uint32_t bitrate_kbps);
  Status PumpOutput();
  Status AppendPacket(const std::uint8_t* data, std::size_t size, IMFSample* sample);
  void ApplyCodecSettings();
  void ApplyGopApi();
  void ApplyRateControl(std::uint32_t bitrate_kbps);
  void SetCodecApiBool(const GUID& api, bool value);
  void SetCodecApiUInt32(const GUID& api, std::uint32_t value);
  void DrainOutputs();
  void NoteHr(const char* stage, long hr);

  ComPtr<IMFTransform> transform_;
  ComPtr<ICodecAPI> codec_api_;
  ComPtr<IMFSample> input_sample_;
  ComPtr<IMFMediaBuffer> input_buffer_;
  ComPtr<IMFSample> output_sample_;

  EncoderConfig config_{};
  std::uint32_t width_{0};
  std::uint32_t height_{0};
  std::size_t nv12_size_{0};

  std::vector<std::uint8_t> sequence_header_;
  std::deque<PacketStorage> packets_;   // 尚未被 TakePacket 取走
  std::deque<PacketStorage> delivered_;  // 已交付，保活到下一次 Encode
  std::deque<std::uint32_t> pending_ids_;

  bool configured_{false};
  bool shutdown_{false};
  // 这个实例到底是硬件 MFT 还是软件 MFT：由枚举标志决定，kind()/caps() 必须跟着它走，
  // 否则日志会拿"配置想要什么"当"实际拿到了什么"（NYCD-47 的病根）。
  bool hardware_{false};
  std::uint32_t next_frame_id_{0};
  std::uint64_t last_pts_us_{0};
  long last_hresult_{0};
  std::uint32_t dumped_frames_{0};  // 诊断落盘计数（默认策略下永远是 0）
};

void MfH264Encoder::NoteHr(const char* stage, long hr) {
  mf_detail::NoteHr("encoder_mf", stage, hr, &last_hresult_);
}

// 打开一个同步 MFT。hardware=true 时只接受 MFT_ENUM_FLAG_HARDWARE 枚举出来的实现。
// 关键是**失败要能被上层区分**：Configure 失败时硬编的失败原因与软编不同（前者多半是
// 驱动/会话限制），所以回退与报错的分叉发生在调用方，不在这里静默吞掉。
Status MfH264Encoder::OpenTransform(bool hardware) {
  Status status;
  if (hardware) {
    // log_pick：把最后激活成功的那颗 MFT 名字写进日志 —— 硬编生效与否要能一眼看见。
    status = mf_detail::ActivateSyncTransformWithFlags(
        MFT_CATEGORY_VIDEO_ENCODER, MFVideoFormat_NV12, MFVideoFormat_H264,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &transform_,
        nullptr, nullptr, MFMediaType_Video, /*log_pick=*/true);
    if (!IsOk(status)) {
      // SORTANDFILTER 不能与 ALL 组合，所以硬件侧只有这一档回退：去掉排序再枚举一次。
      status = mf_detail::ActivateSyncTransformWithFlags(
          MFT_CATEGORY_VIDEO_ENCODER, MFVideoFormat_NV12, MFVideoFormat_H264,
          MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SYNCMFT, &transform_);
    }
  } else {
    status = mf_detail::ActivateSyncTransform(MFT_CATEGORY_VIDEO_ENCODER, MFVideoFormat_NV12,
                                              MFVideoFormat_H264, &transform_);
  }
  if (!IsOk(status)) {
    return status;
  }
  // 现场判据（2026-12-12）：MF 的硬件编码 MFT 是不是异步的、有没有被解锁。
  // NVIDIA 的 MFT 在 RTWorkQ 工作线程里崩过两次（nvEncMFTH264x.dll），而"解锁异步 MFT
  // 当同步用"从来就不是受支持的用法 —— 这一行让下一次现场能直接分开"异步没被拦住"与
  // "同步路径自己坏"。
  {
    ComPtr<IMFAttributes> attributes;
    if (SUCCEEDED(transform_->GetAttributes(attributes.GetAddressOf())) && attributes) {
      UINT32 is_async = 0;
      UINT32 unlocked = 0;
      attributes->GetUINT32(MF_TRANSFORM_ASYNC, &is_async);
      attributes->GetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, &unlocked);
      std::printf("encoder_mf transform_async=%u unlock=%u hardware=%d\n",
                  static_cast<unsigned>(is_async), static_cast<unsigned>(unlocked),
                  hardware ? 1 : 0);
      std::fflush(stdout);
    }
  }
  status = mf_detail::ConfigureSyncTransform(transform_.Get(), /*reject_async=*/true);
  if (!IsOk(status)) {
    // 异步 MFT（NVIDIA H.264 编码器）被拒绝：把它当同步用会在 RTWorkQ 工作线程里崩，
    // 见 mf_common.hpp 的 ConfigureSyncTransform 注释。这里如实退回软编，不偷偷解锁。
    std::printf("encoder_mf async_mft rejected=1 hardware=%d status=%s\n", hardware ? 1 : 0,
                StatusName(status));
    std::fflush(stdout);
    if (hardware && status == Status::NotSupported) {
      g_hardware_mft_rejected.store(true);
    }
    transform_.Reset();
    return status;
  }
  hardware_ = hardware;
  return Status::Ok;
}

Status MfH264Encoder::Open() {
  const bool want_hardware = config_.prefer_hardware || config_.require_hardware;
  Status status = Status::NotSupported;
  if (want_hardware && g_hardware_mft_rejected.load()) {
    // 已经证明这台机器的硬件 MFT 是异步的：不再花 6 秒去 Activate 一次再拒绝。
    std::printf("encoder_fallback reason=hardware_async_unsupported cached=1\n");
    std::fflush(stdout);
    status = Status::NotSupported;
  } else if (want_hardware) {
    status = OpenTransform(true);
    if (!IsOk(status) && config_.require_hardware) {
      // 用户点名要硬编：不许悄悄换软编，否则"我选了硬件"和"我看的是硬件"之间出现缺口。
      std::printf("encoder_fallback reason=hardware_required_unavailable status=%s\n",
                  StatusName(status));
      std::fflush(stdout);
      return status;
    }
    if (!IsOk(status)) {
      std::printf("encoder_fallback reason=hardware_unavailable status=%s\n", StatusName(status));
      std::fflush(stdout);
    }
  }
  if (!IsOk(status)) {
    status = OpenTransform(false);
    if (!IsOk(status)) {
      return status;
    }
  }

  ComPtr<ICodecAPI> codec_api;
  if (SUCCEEDED(transform_.As(&codec_api)) && codec_api) {
    codec_api_ = codec_api;
  }
  // codec_api_ 为空不是错误：RequestKeyframe 会返回 NotFound，caps() 不谎报。
  // 这里先下一次低延迟/无 B 帧设置：部分 MFT 在 SetOutputType 前就读取这些 CodecAPI 属性。
  ApplyCodecSettings();
  return Status::Ok;
}

void MfH264Encoder::SetCodecApiBool(const GUID& api, bool value) {
  if (codec_api_ == nullptr) {
    return;
  }
  if (FAILED(codec_api_->IsSupported(&api))) {
    return;
  }
  VARIANT variant;
  ::VariantInit(&variant);
  variant.vt = VT_BOOL;
  variant.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
  codec_api_->SetValue(&api, &variant);
  ::VariantClear(&variant);
}

void MfH264Encoder::SetCodecApiUInt32(const GUID& api, std::uint32_t value) {
  if (codec_api_ == nullptr) {
    return;
  }
  if (FAILED(codec_api_->IsSupported(&api))) {
    return;
  }
  VARIANT variant;
  ::VariantInit(&variant);
  variant.vt = VT_UI4;
  variant.ulVal = value;
  codec_api_->SetValue(&api, &variant);
  ::VariantClear(&variant);
}

void MfH264Encoder::ApplyCodecSettings() {
  // 低延迟 + 无 B 帧 + 实时模式：远程桌面的端到端延迟目标要求「进一帧、出一帧」。
  // 这些属性不是所有 MFT 都支持，逐个 IsSupported 后再设，失败不阻断（低延迟属性已在
  // MF_LOW_LATENCY 里设过一次）。
  SetCodecApiBool(kCodecApiLowLatency, true);
  SetCodecApiUInt32(kCodecApiBPictureCount, 0);
  SetCodecApiBool(kCodecApiRealTime, true);
}

// GOP 只能通过 CodecAPI 设，而且必须在 SetOutputType **之后**、ProcessInput 之前：
// 媒体类型上的 MF_MT_MAX_KEYFRAME_SPACING 实测无效（2026-12-01 现场：设 250 后仍每 30 帧
// 一颗 IDR），说明这条 MFT 只认 CodecAPI。设完必须回读确认，再回读失败也照样往下走 ——
// 「设了就当成了」会让"IDR 开销"这类结论全建立在假象上。
void MfH264Encoder::ApplyGopApi() {
  if (codec_api_ == nullptr) {
    std::printf("encoder_mf gop_api=no_codec_api interval=%u\n",
                static_cast<unsigned>(config_.keyframe_interval));
    return;
  }
  const GUID api = kCodecApiGopSize;
  if (FAILED(codec_api_->IsSupported(&api))) {
    std::printf("encoder_mf gop_api=unsupported interval=%u\n",
                static_cast<unsigned>(config_.keyframe_interval));
    return;
  }
  VARIANT variant;
  ::VariantInit(&variant);
  variant.vt = VT_UI4;
  variant.ulVal = config_.keyframe_interval;
  const HRESULT set_hr = codec_api_->SetValue(&api, &variant);
  ::VariantClear(&variant);
  // 回读：SetValue 返回 S_OK 不代表生效（很多 MFT 对不认识的属性也回 S_OK）。
  VARIANT readback;
  ::VariantInit(&readback);
  const HRESULT get_hr = codec_api_->GetValue(&api, &readback);
  std::uint32_t stored = 0;
  if (SUCCEEDED(get_hr) && readback.vt == VT_UI4) {
    stored = readback.ulVal;
  }
  ::VariantClear(&readback);
  std::printf("encoder_mf gop_api=set interval=%u set_hr=0x%08lX stored=%u get_hr=0x%08lX "
              "verified=%d\n",
              static_cast<unsigned>(config_.keyframe_interval),
              static_cast<unsigned long>(set_hr), static_cast<unsigned>(stored),
              static_cast<unsigned long>(get_hr),
              (SUCCEEDED(set_hr) && SUCCEEDED(get_hr) && stored == config_.keyframe_interval) ? 1
                                                                                            : 0);
  std::fflush(stdout);
}

// 码控：硬件 MFT **不认**媒体类型上的 MF_MT_AVG_BITRATE。
// 2026-12-01 实测：目标 4000 kbps，NVENC 实发 1386 kbps（长稳时 1141）。也就是说在补这段之前，
// 「同码率比 SSIM」是在拿两份花销完全不同的码流比较，结论必然是错的。
// 为什么用 PeakConstrainedVBR 而不是 CBR：EncoderConfig 本来就有 target 与 max 两个数
// （会话层按 1.5 倍给 max），这个模式正好一一对应；CBR 是设置失败时的退化选择。
void MfH264Encoder::ApplyRateControl(std::uint32_t bitrate_kbps) {
  if (codec_api_ == nullptr) {
    return;
  }
  const std::uint32_t max_kbps =
      config_.max_bitrate_kbps > bitrate_kbps ? config_.max_bitrate_kbps : bitrate_kbps;
  // 顺序有意义：先模式、再 mean/max。部分 MFT 在模式未设时会把 mean 当建议值忽略掉。
  SetCodecApiUInt32(kCodecApiRateControlMode, kRateControlPeakConstrainedVbr);
  SetCodecApiUInt32(kCodecApiMeanBitRate, bitrate_kbps * 1000u);
  SetCodecApiUInt32(kCodecApiMaxBitRate, max_kbps * 1000u);
  // 回读：设了不等于生效，这条日志是"HDR 式"的证据，也是 A/B 里 kbps_avg 的解释。
  // 三个属性都要回读：只看 mean 会得出"码控已生效"的结论，而真正约束上限的是 mode 与 max。
  VARIANT readback;
  ::VariantInit(&readback);
  std::uint32_t stored = 0;
  const HRESULT get_hr = codec_api_->GetValue(&kCodecApiMeanBitRate, &readback);
  if (SUCCEEDED(get_hr) && readback.vt == VT_UI4) {
    stored = readback.ulVal / 1000u;
  }
  ::VariantClear(&readback);
  VARIANT mode_read{};
  ::VariantInit(&mode_read);
  std::uint32_t stored_mode = 0xFFFFFFFFu;
  const HRESULT get_mode = codec_api_->GetValue(&kCodecApiRateControlMode, &mode_read);
  if (SUCCEEDED(get_mode) && mode_read.vt == VT_UI4) {
    stored_mode = mode_read.ulVal;
  }
  ::VariantClear(&mode_read);
  VARIANT max_read{};
  ::VariantInit(&max_read);
  std::uint32_t stored_max = 0;
  const HRESULT get_max = codec_api_->GetValue(&kCodecApiMaxBitRate, &max_read);
  if (SUCCEEDED(get_max) && max_read.vt == VT_UI4) {
    stored_max = max_read.ulVal / 1000u;
  }
  ::VariantClear(&max_read);
  std::printf("encoder_mf rate_ctrl_readback mode=%lu max_kbps=%u\x0A",
              static_cast<unsigned long>(stored_mode), static_cast<unsigned>(stored_max));
  std::fflush(stdout);
  std::printf("encoder_mf rate_control mode=peak_vbr target_kbps=%u max_kbps=%u stored_kbps=%u"
              " verified=%d hardware=%d\n",
              static_cast<unsigned>(bitrate_kbps), static_cast<unsigned>(max_kbps),
              static_cast<unsigned>(stored),
              (SUCCEEDED(get_hr) && stored == bitrate_kbps) ? 1 : 0, hardware_ ? 1 : 0);
  std::fflush(stdout);
}

Status MfH264Encoder::ConfigureOutputType(std::uint32_t bitrate_kbps) {
  ComPtr<IMFMediaType> output_type;
  HRESULT hr = ::MFCreateMediaType(output_type.GetAddressOf());
  if (FAILED(hr)) {
    NoteHr("MFCreateMediaType(output)", hr);
    return FromHr(hr);
  }
  hr = output_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  if (SUCCEEDED(hr)) {
    hr = output_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
  }
  if (SUCCEEDED(hr)) {
    hr = output_type->SetUINT32(MF_MT_AVG_BITRATE, bitrate_kbps * 1000u);
  }
  if (SUCCEEDED(hr)) {
    hr = output_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  }
  if (SUCCEEDED(hr)) {
    hr = MFSetAttributeSize(output_type.Get(), MF_MT_FRAME_SIZE, width_, height_);
  }
  if (SUCCEEDED(hr)) {
    hr = MFSetAttributeRatio(output_type.Get(), MF_MT_FRAME_RATE, config_.fps, 1);
  }
  if (SUCCEEDED(hr)) {
    hr = MFSetAttributeRatio(output_type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  }
  if (SUCCEEDED(hr)) {
    // 把 EncoderConfig.keyframe_interval 映射成最大关键帧间隔（帧数）。
    // 不设时由 MFT 自己选 GOP，实测与配置不符（60 帧里出现 2 个 IDR）。
    hr = output_type->SetUINT32(MF_MT_MAX_KEYFRAME_SPACING, config_.keyframe_interval);
  }
  if (SUCCEEDED(hr)) {
    hr = transform_->SetOutputType(0, output_type.Get(), 0);
  }
  if (FAILED(hr)) {
    NoteHr("SetOutputType(H264)", hr);
    return FromHr(hr);
  }
  return Status::Ok;
}

Status MfH264Encoder::ApplyTypes() {
  Status status = ConfigureOutputType(config_.target_bitrate_kbps);
  if (!IsOk(status)) {
    return status;
  }

  ComPtr<IMFMediaType> input_type;
  status = mf_detail::MakeVideoType(MFVideoFormat_NV12, width_, height_, config_.fps, &input_type);
  if (!IsOk(status)) {
    NoteHr("MFCreateMediaType(input)", E_FAIL);
    return status;
  }
  status = mf_detail::SetInputTypeVerified(transform_.Get(), input_type.Get(), "encoder_mf",
                                           "SetInputType(NV12)", &last_hresult_);
  if (!IsOk(status)) {
    return status;
  }

  status = EnsureInputSample();
  if (!IsOk(status)) {
    return status;
  }

  MFT_OUTPUT_STREAM_INFO stream_info{};
  const HRESULT hr = transform_->GetOutputStreamInfo(0, &stream_info);
  if (FAILED(hr)) {
    NoteHr("GetOutputStreamInfo", hr);
    return FromHr(hr);
  }
  // 输出类型可能变了，旧缓冲尺寸不再可靠；PumpOutput 会按新的 cbSize 重建。
  output_sample_.Reset();
  // 有些 MFT 报的 cbSize 偏小，PumpOutput 分配时取 max(cbSize, 一帧 NV12)。

  status = ReadSequenceHeader();
  if (!IsOk(status) && status != Status::NotFound) {
    return status;
  }

  // 类型协商完成后再次确认低延迟属性（MFT 可能在这时才接受）。
  ApplyCodecSettings();

  status = mf_detail::StartStreamingLogged(transform_.Get(), "encoder_mf", "ProcessMessage(START)",
                                           &last_hresult_);
  return status;
}

Status MfH264Encoder::EnsureInputSample() {
  Nv12Layout layout{};
  if (!ComputeNv12Layout(config_.width, config_.height, &layout)) {
    return Status::InvalidArgument;
  }
  if (layout.size > MAXDWORD) {
    return Status::NotSupported;
  }
  if (input_sample_ && input_buffer_ && nv12_size_ == layout.size) {
    return Status::Ok;
  }
  input_sample_.Reset();
  input_buffer_.Reset();

  const Status created = mf_detail::CreateMemorySample(layout.size, &input_sample_, &input_buffer_);
  if (!IsOk(created)) {
    return created;
  }
  const HRESULT hr = input_buffer_->SetCurrentLength(static_cast<DWORD>(layout.size));
  if (FAILED(hr)) {
    NoteHr("input sample 初始化", hr);
    input_sample_.Reset();
    input_buffer_.Reset();
    return FromHr(hr);
  }
  nv12_size_ = layout.size;
  return Status::Ok;
}

Status MfH264Encoder::ReadSequenceHeader() {
  if (transform_ == nullptr) {
    return Status::Internal;
  }
  // IMFTransform 没有 GetOutputType；读取「编码器实际采用的输出类型」要用
  // GetOutputAvailableType（MF 官方编码教程同样这样做）。
  ComPtr<IMFMediaType> negotiated;
  HRESULT hr = transform_->GetOutputAvailableType(0, 0, negotiated.GetAddressOf());
  if (FAILED(hr)) {
    NoteHr("GetOutputAvailableType", hr);
    return FromHr(hr);
  }
  std::vector<std::uint8_t> header;
  const Status read = mf_detail::ReadSequencedBlob(negotiated.Get(), &header);
  if (!IsOk(read) || read == Status::NotFound) {
    return read;
  }
  if (!StartsWithStartCode(header.data(), header.size())) {
    // 理论上不会发生；若 MFT 给的是 AVCC 长度前缀，前置起始码会得到错误的包。
    // P1 只按键 Annex-B 处理，宁可报 NotSupported 也不输出坏流。
    return Status::NotSupported;
  }
  sequence_header_ = std::move(header);
  return Status::Ok;
}

Status MfH264Encoder::Configure(const EncoderConfig& config) {
  if (shutdown_) {
    return Status::Internal;
  }
  const Status valid = ValidateEncoderConfig(config);
  if (valid != Status::Ok) {
    // 尺寸/码率/编码组合的合法性由 common 策略层定义；平台层只执行，不重复判 profile。
    return valid;
  }

  // NV12 要求偶数尺寸：与 color_convert 同规则，向下取偶并写回配置。
  EncoderConfig normalized = config;
  normalized.width = static_cast<std::uint16_t>(config.width & ~1u);
  normalized.height = static_cast<std::uint16_t>(config.height & ~1u);
  if (normalized.width < 2 || normalized.height < 2) {
    return Status::InvalidArgument;
  }

  if (configured_ && normalized.width == config_.width && normalized.height == config_.height &&
      normalized.fps == config_.fps && normalized.target_bitrate_kbps == config_.target_bitrate_kbps &&
      normalized.max_bitrate_kbps == config_.max_bitrate_kbps &&
      normalized.keyframe_interval == config_.keyframe_interval) {
    return Status::Ok;  // 幂等
  }

  // config_ 必须在 Open() **之前**落地：Open() 要靠 prefer_hardware/require_hardware 决定
  // 枚举哪一组 MFT。先前这两行放在 Open() 之后，于是 config_ 还是默认值，"要硬编"这件事
  // 在平台层根本没被看见（日志上表现为 requested=mf_hardware actual=mf_software 且没有回退原因）。
  config_ = normalized;
  width_ = normalized.width;
  height_ = normalized.height;

  if (transform_ == nullptr) {
    const Status opened = Open();
    if (!IsOk(opened)) {
      return opened;
    }
  } else {
    // 重配前必须退出流式状态，否则 SetOutputType/SetInputType 会返回 MF_E_..。
    transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    packets_.clear();
    delivered_.clear();
    pending_ids_.clear();
  }

  const Status status = ApplyTypes();
  if (!IsOk(status)) {
    // 失败时把 HRESULT 打出来：公共 Status 只有 8 个值，"Internal" 背后可能是
    // MF_E_INVALIDMEDIATYPE / E_FAIL / 驱动专属码，不回看 hr 就只能猜是哪一跳断的。
    std::printf("encoder_mf apply_types failed status=%s hr=0x%08lX size=%ux%u fps=%u kbps=%u"
                " hardware=%d\n",
                StatusName(status), static_cast<unsigned long>(last_hresult_),
                static_cast<unsigned>(width_), static_cast<unsigned>(height_),
                static_cast<unsigned>(config_.fps),
                static_cast<unsigned>(config_.target_bitrate_kbps), hardware_ ? 1 : 0);
    std::fflush(stdout);
    configured_ = false;
    return status;
  }
  configured_ = true;
  // SetOutputType 之后才设 GOP 与码控：之前设的属性会被这次 SetOutputType 覆盖掉。
  ApplyGopApi();
  ApplyRateControl(config_.target_bitrate_kbps);
  return Status::Ok;
}

Status MfH264Encoder::Encode(ByteSpan bgra, std::uint32_t stride, std::uint64_t pts_us) {
  EnsureThreadCom();
  if (shutdown_) {
    return Status::Internal;
  }
  if (!configured_ || transform_ == nullptr || input_buffer_ == nullptr) {
    return Status::Internal;
  }
  if (bgra.data == nullptr || stride == 0) {
    return Status::InvalidArgument;
  }
  // 契约：上一次 TakePacket 返回的指针只保证到本次调用为止。
  delivered_.clear();

  BYTE* destination = nullptr;
  DWORD capacity = 0;
  DWORD current = 0;
  HRESULT hr = input_buffer_->Lock(&destination, &capacity, &current);
  if (FAILED(hr)) {
    NoteHr("input Lock", hr);
    return FromHr(hr);
  }
  const Status converted = BgraToNv12(bgra, stride, config_.width, config_.height, destination, capacity);
  if (!IsOk(converted)) {
    input_buffer_->Unlock();
    return converted;
  }
  // 落盘必须在这里：destination 还锁着，拿到的就是 MFT 真正会读的那份 NV12。
  {
    const EncodeDump& dump = EncodeDumpConfig();
    if (dump.frames > 0 && dumped_frames_ < dump.frames) {
      DumpEncodeInput(dump, dumped_frames_, bgra.data, stride, destination, nv12_size_, config_.width,
                      config_.height, pts_us);
      ++dumped_frames_;
    }
  }
  hr = input_buffer_->Unlock();
  if (FAILED(hr)) {
    NoteHr("input Unlock", hr);
    return FromHr(hr);
  }
  hr = input_buffer_->SetCurrentLength(static_cast<DWORD>(nv12_size_));
  if (SUCCEEDED(hr)) {
    hr = input_sample_->SetSampleTime(static_cast<LONGLONG>(pts_us) * 10);  // 100ns
  }
  if (SUCCEEDED(hr)) {
    hr = input_sample_->SetSampleDuration(static_cast<LONGLONG>(10'000'000u / config_.fps));
  }
  if (FAILED(hr)) {
    NoteHr("input sample 时间戳", hr);
    return FromHr(hr);
  }

  const Status submitted = mf_detail::SubmitFrame(transform_.Get(), input_sample_.Get(), "encoder_mf",
                                                  &last_hresult_, [this]() { DrainOutputs(); });
  if (!IsOk(submitted)) {
    return submitted;
  }

  pending_ids_.push_back(next_frame_id_);
  ++next_frame_id_;
  last_pts_us_ = pts_us;

  // 非阻塞：把当前能立即取到的输出搬进包队列（不为了等输出而空转）。
  DrainOutputs();
  return Status::Ok;
}

Status MfH264Encoder::PumpOutput() {
  for (int attempt = 0; attempt < 2; ++attempt) {
    const mf_detail::OutputFetch fetched = mf_detail::FetchOutput(
        transform_.Get(), "encoder_mf", [this](DWORD cb_size, IMFSample** sample) -> Status {
          // 路径 A：MFT 不自带 sample，必须由我们提供（否则部分 MFT 直接 E_INVALIDARG）。
          return mf_detail::EnsureOutputSample(&output_sample_, cb_size, nv12_size_, sample);
        });
    if (fetched.kind == mf_detail::OutputKind::kStreamChange) {
      // 输出格式在流中变化：按 MF 文档重新取一次协商类型再重设，然后重试。
      ComPtr<IMFMediaType> new_type;
      if (SUCCEEDED(transform_->GetOutputAvailableType(0, 0, new_type.GetAddressOf())) && new_type) {
        transform_->SetOutputType(0, new_type.Get(), 0);
      }
      ReadSequenceHeader();
      continue;
    }
    IMFSample* sample = nullptr;
    const Status taken = mf_detail::TakeFrameSample(&fetched, &sample);
    if (!IsOk(taken)) {
      return taken;
    }

    // 路径 B：MFT 自己分配 sample 时 fetched 已接管所有权（fetched 保活到本帧处理完）。
    ComPtr<IMFMediaBuffer> buffer;
    HRESULT hr = sample->ConvertToContiguousBuffer(buffer.GetAddressOf());
    if (FAILED(hr)) {
      NoteHr("ConvertToContiguousBuffer", hr);
      return FromHr(hr);
    }
    BYTE* data = nullptr;
    DWORD max_length = 0;
    DWORD current_length = 0;
    hr = buffer->Lock(&data, &max_length, &current_length);
    if (FAILED(hr)) {
      NoteHr("output Lock", hr);
      return FromHr(hr);
    }
    const Status appended = AppendPacket(data, current_length, sample);
    buffer->Unlock();
    return appended;
  }
  return Status::NotFound;
}

Status MfH264Encoder::AppendPacket(const std::uint8_t* data, std::size_t size, IMFSample* sample) {
  if (data == nullptr || size == 0) {
    return Status::NotFound;
  }
  AnnexBNalStats raw = ScanAnnexB(data, size);
  if (!raw.sps || !raw.pps) {
    // 序列头可能直到首个输出才出现；再读一次（失败不影响本包）。
    if (sequence_header_.empty()) {
      ReadSequenceHeader();
    }
  }

  const bool needs_header = raw.idr && !(raw.sps && raw.pps) && !sequence_header_.empty();
  PacketStorage storage;
  if (needs_header) {
    storage.bytes.reserve(sequence_header_.size() + size);
    storage.bytes.insert(storage.bytes.end(), sequence_header_.begin(), sequence_header_.end());
  }
  storage.bytes.insert(storage.bytes.end(), data, data + size);

  const AnnexBNalStats final_stats = ScanAnnexB(storage.bytes.data(), storage.bytes.size());

  bool clean_point = false;
  if (sample != nullptr) {
    UINT32 value = 0;
    if (SUCCEEDED(sample->GetUINT32(MFSampleExtension_CleanPoint, &value))) {
      clean_point = value != 0;
    }
  }

  LONGLONG sample_time = 0;
  std::uint64_t pts_us = last_pts_us_;
  if (sample != nullptr && SUCCEEDED(sample->GetSampleTime(&sample_time)) && sample_time >= 0) {
    pts_us = static_cast<std::uint64_t>(sample_time / 10);
  }

  storage.keyframe = final_stats.idr || clean_point;
  storage.pts_us = pts_us;
  storage.frame_id = pending_ids_.empty() ? next_frame_id_ : pending_ids_.front();
  if (!pending_ids_.empty()) {
    pending_ids_.pop_front();
  }
  storage.nals = static_cast<std::uint8_t>(final_stats.start_codes > 255 ? 255 : final_stats.start_codes);
  storage.has_sps_pps = final_stats.sps && final_stats.pps;

  packets_.push_back(std::move(storage));
  return Status::Ok;
}

void MfH264Encoder::DrainOutputs() {
  mf_detail::DrainPending(16, [this]() { return PumpOutput(); });
}

Status MfH264Encoder::TakePacket(EncodedPacket* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (shutdown_) {
    return Status::Internal;
  }
  if (packets_.empty()) {
    return Status::NotFound;
  }
  delivered_.push_back(std::move(packets_.front()));
  packets_.pop_front();
  const PacketStorage& packet = delivered_.back();
  out->data = packet.bytes.data();
  out->size = packet.bytes.size();
  out->keyframe = packet.keyframe;
  out->pts_us = packet.pts_us;
  out->frame_id = packet.frame_id;
  out->nals = packet.nals;
  out->has_sps_pps = packet.has_sps_pps;
  return Status::Ok;
}

Status MfH264Encoder::SetTargetBitrate(std::uint32_t kbps) {
  if (shutdown_) {
    return Status::Internal;
  }
  if (kbps == 0) {
    return Status::InvalidArgument;
  }
  if (!configured_ || transform_ == nullptr) {
    config_.target_bitrate_kbps = kbps;
    return Status::Ok;
  }
  if (kbps == config_.target_bitrate_kbps) {
    return Status::Ok;
  }

  // MF H.264 编码器只认输出类型上的 MF_MT_AVG_BITRATE；改它必须退出流式状态。
  // 代价：FLUSH 丢掉尚未取出的输出，调用方应在切码率前把包取空。
  const std::uint32_t previous = config_.target_bitrate_kbps;
  const Status flushed = mf_detail::FlushLogged(transform_.Get(), "encoder_mf", "FLUSH(bitrate)",
                                                &last_hresult_);
  if (!IsOk(flushed)) {
    return flushed;
  }
  packets_.clear();
  delivered_.clear();
  pending_ids_.clear();

  const Status reconfigured = ConfigureOutputType(kbps);
  if (!IsOk(reconfigured)) {
    // 回滚：把旧码率重新设回去，尽量让编码器回到可工作状态。
    config_.target_bitrate_kbps = previous;
    ConfigureOutputType(previous);
    mf_detail::StartStreaming(transform_.Get(), nullptr);
    return reconfigured;
  }
  config_.target_bitrate_kbps = kbps;

  ReadSequenceHeader();
  const Status restarted = mf_detail::StartStreamingLogged(transform_.Get(), "encoder_mf",
                                                           "ProcessMessage(restart after bitrate)",
                                                           &last_hresult_);
  if (!IsOk(restarted)) {
    return restarted;
  }

  // 重配后码控也要重设：ConfigureOutputType 换掉输出类型会清掉 CodecAPI 里的码率。
  ApplyRateControl(kbps);
  // 重配后解码器需要重新同步：能强制就强制，不能只当作「关键帧能力不足」，不影响码率已生效。
  RequestKeyframe();
  return Status::Ok;
}

Status MfH264Encoder::RequestKeyframe() {
  if (shutdown_) {
    return Status::Internal;
  }
  if (!configured_ || codec_api_ == nullptr) {
    return Status::NotFound;
  }
  // ICodecAPI::IsSupported 只有一个参数（S_OK = 支持，E_NOTIMPL = 不支持）。
  HRESULT hr = codec_api_->IsSupported(&kCodecApiForceKeyFrame);
  if (FAILED(hr)) {
    return Status::NotFound;
  }
  VARIANT value;
  ::VariantInit(&value);
  value.vt = VT_UI4;
  value.ulVal = 1;
  hr = codec_api_->SetValue(&kCodecApiForceKeyFrame, &value);
  ::VariantClear(&value);
  if (FAILED(hr)) {
    NoteHr("ICodecAPI::SetValue(ForceKeyFrame)", hr);
    return FromHr(hr);
  }
  return Status::Ok;
}

EncoderCaps MfH264Encoder::caps() const {
  if (shutdown_ || !configured_) {
    return EncoderCaps{};
  }
  EncoderCaps result = mf_detail::SoftwareCaps(width_, height_);
  // 只有真的拿到硬编 MFT 才报 hardware=1：上层据此决定要不要进一步协商 4K/H.265。
  result.hardware = hardware_;
  return result;
}

void MfH264Encoder::Shutdown() {
  if (shutdown_) {
    return;
  }
  shutdown_ = true;
  if (transform_ != nullptr) {
    transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
  }
  packets_.clear();
  delivered_.clear();
  pending_ids_.clear();
  sequence_header_.clear();
  output_sample_.Reset();
  input_sample_.Reset();
  input_buffer_.Reset();
  codec_api_.Reset();
  transform_.Reset();
  mf_detail::ReleaseMf();
}


// ---------------------------------------------------------------------------
// 编码能力探测（MediaEngine::QueryCaps 的真值来源）
// ---------------------------------------------------------------------------
// 纪律：**能实测的一律实测，实测不到的保持 false/0，不写死数字**。
//   * h264：真的用 NV12→H.264 装一个同步 MFT —— 这就是产品路径 CreateVideoEncoder
//     要做的事，装不起来就报 false（枚举得到不等于能用，这条差别踩过）；
//   * h265 / av1：只枚举（输入类型传 nullptr）。它们不是本交付的产物路径，装起来也没有
//     意义，但「这台机器有没有这个编码器」是有意义的答案；输入子类型写死 NV12 会把
//     输入本来是 I420/P010 的 AV1 编码器误判成不存在；
//   * hardware：按 H.264 输出枚举一次带 MFT_ENUM_FLAG_HARDWARE 的集合 —— 有独立硬件
//     编码器 MFT 才算 true；
//   * max_width/max_height：从大到小**试装**（SetOutputType + SetInputType 都接受才算）。
//     MF 的编码 MFT 没有「最大尺寸」标准属性（MF_MT_FRAME_SIZE 是实际值，不是范围），
//     所以除了试装没有别的实测手段；一档都配不上就保持 0 = 未知，而不是退回到一个
//     看起来合理的数字。
namespace {

// 输入类型传 nullptr = 不限输入子类型（见上面的 AV1 说明）。
bool HasEncoderForSubtype(const GUID& output_subtype, UINT32 flags) {
  MFT_REGISTER_TYPE_INFO output_info{MFMediaType_Video, output_subtype};
  IMFActivate** activations = nullptr;
  UINT32 count = 0;
  const HRESULT hr =
      ::MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &output_info, &activations, &count);
  if (activations != nullptr) {
    for (UINT32 index = 0; index < count; ++index) {
      activations[index]->Release();
    }
    ::CoTaskMemFree(activations);
  }
  return SUCCEEDED(hr) && count > 0;
}

bool SizeConfigures(const GUID& output_subtype, std::uint32_t width, std::uint32_t height) {
  ComPtr<IMFTransform> transform;
  if (!IsOk(mf_detail::ActivateSyncTransform(MFT_CATEGORY_VIDEO_ENCODER, MFVideoFormat_NV12,
                                            output_subtype, &transform))) {
    return false;
  }
  if (!IsOk(mf_detail::ConfigureSyncTransform(transform.Get(), /*reject_async=*/true))) {
    return false;
  }
  ComPtr<IMFMediaType> output_type;
  if (FAILED(::MFCreateMediaType(output_type.GetAddressOf()))) {
    return false;
  }
  HRESULT hr = output_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  if (SUCCEEDED(hr)) {
    hr = output_type->SetGUID(MF_MT_SUBTYPE, output_subtype);
  }
  if (SUCCEEDED(hr)) {
    hr = output_type->SetUINT32(MF_MT_AVG_BITRATE, 8000u * 1000u);
  }
  if (SUCCEEDED(hr)) {
    hr = output_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  }
  if (SUCCEEDED(hr)) {
    hr = ::MFSetAttributeSize(output_type.Get(), MF_MT_FRAME_SIZE, width, height);
  }
  if (SUCCEEDED(hr)) {
    hr = ::MFSetAttributeRatio(output_type.Get(), MF_MT_FRAME_RATE, 30, 1);
  }
  if (SUCCEEDED(hr)) {
    hr = ::MFSetAttributeRatio(output_type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  }
  if (SUCCEEDED(hr)) {
    hr = transform->SetOutputType(0, output_type.Get(), 0);
  }
  if (FAILED(hr)) {
    return false;
  }
  ComPtr<IMFMediaType> input_type;
  if (!IsOk(mf_detail::MakeVideoType(MFVideoFormat_NV12, width, height, 30, &input_type))) {
    return false;
  }
  return IsOk(mf_detail::SetInputTypeVerified(transform.Get(), input_type.Get(), "encoder_probe",
                                              "SetInputType(NV12)", nullptr));
}

}  // namespace

}  // namespace

EncoderCaps ProbeMfEncoderCaps() {
  // 静态初始化保证只探测一次（C++11 起线程安全），结果在进程生命周期内不会变。
  static const EncoderCaps probed = []() {
    EncoderCaps result{};
    if (!IsOk(mf_detail::AcquireMf())) {
      return result;  // MF 起不来（没有 Media Foundation）：什么都不报，不猜
    }
    ComPtr<IMFTransform> encoder;
    result.h264 = IsOk(mf_detail::ActivateSyncTransform(MFT_CATEGORY_VIDEO_ENCODER,
                                                        MFVideoFormat_NV12, MFVideoFormat_H264,
                                                        &encoder));
    result.h265 = HasEncoderForSubtype(MFVideoFormat_HEVC, MFT_ENUM_FLAG_ALL);
    result.av1 = HasEncoderForSubtype(MFVideoFormat_AV1, MFT_ENUM_FLAG_ALL);
    result.hardware = HasEncoderForSubtype(MFVideoFormat_H264,
                                           MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER);
    if (result.h264) {
      // 档位只是「探针」：任一档被接受就证明至少能配到这么大，所以报回去的是
      // 下界（不是「最大值」）。不写更多档位是因为每一档都要真装一次 MFT。
      static const std::uint32_t kLadder[][2] = {
          {4096, 2304}, {3840, 2160}, {2560, 1600}, {1920, 1088}, {1280, 720}};
      for (const auto& size : kLadder) {
        if (SizeConfigures(MFVideoFormat_H264, size[0], size[1])) {
          result.max_width = size[0];
          result.max_height = size[1];
          break;
        }
      }
    }
    return result;
  }();
  return probed;
}


Status CreateVideoEncoder(const EncoderConfig& config, VideoEncoder** out) {
  return mf_detail::CreatePlatformInstance<VideoEncoder, MfH264Encoder>(config, out);
}

}  // namespace media
}  // namespace nycdesk
