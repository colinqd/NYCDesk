// 本机 H.264 编码器候选探测（Windows / Media Foundation）。
//
// 为什么要一个独立的探测：NYCD-61 实测软件 MFT 的 GOP 被钉在 1 秒（CODECAPI_AVEncMPVGOPSize
// 设 60 回成功、实测仍 30 帧），IDR 占了 2000 kbps 下 16.9% 的码率。要回答"硬件 MFT 能不能
// 接受 2 秒 GOP"，第一件事不是改代码，而是**把本机有哪些编码器、各自认哪些能力说清楚**。
// 靠"我记得 N 卡能设 GOP"这种记忆做决策，最后一定是在一条没被验证的路上做优化。
//
// 口径（三条，缺一条这条日志就不可信）：
//   1. 探测 = 真的激活并真心配一次输出类型。枚举器说有，不等于能初始化（驱动/会话限制）。
//   2. GOP 一律"设 + 回读"两件事分开报：很多 MFT 对不认识的属性也回 S_OK，
//      只报 set_hr 等于自欺。真正生效与否由会话里的 `gop_api=… measured=…` 说了算。
//   3. 探不到的字段不写。宁可日志少一段，也不要出现"猜出来的能力"。

#include "mf_common.hpp"

#include <icodecapi.h>
#include <codecapi.h>

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <string>
#include <vector>

#include "nycdesk/media/encoder.hpp"

namespace nycdesk {
namespace media {
namespace {

using Microsoft::WRL::ComPtr;

std::string Narrow(const wchar_t* text) {
  if (text == nullptr || text[0] == L'\0') {
    return std::string();
  }
  const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (needed <= 1) {
    return std::string();
  }
  std::string out(static_cast<std::size_t>(needed - 1), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), needed, nullptr, nullptr);
  return out;
}

std::string FriendlyName(IMFActivate* activate) {
  wchar_t buffer[512] = {};
  UINT32 length = 0;
  if (FAILED(activate->GetString(MFT_FRIENDLY_NAME_Attribute, buffer,
                                 static_cast<UINT32>(std::size(buffer)), &length)) ||
      length == 0) {
    return std::string();
  }
  buffer[std::size(buffer) - 1] = L'\0';
  return Narrow(buffer);
}

UINT32 AttrU32(IMFAttributes* attributes, const GUID& key, UINT32 fallback) {
  UINT32 value = 0;
  if (attributes == nullptr || FAILED(attributes->GetUINT32(key, &value))) {
    return fallback;
  }
  return value;
}

bool CodecApiSupports(ICodecAPI* api, const GUID& key) {
  return api != nullptr && SUCCEEDED(api->IsSupported(&key));
}

struct Probe {
  std::string name;
  bool hardware{false};
  bool usable{false};
  const char* reason{"ok"};
  bool gop_ctl{false};
  std::uint32_t gop_readback{0};
  bool low_latency{false};
  bool bframes_zero{false};
  bool realtime{false};
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t fps{0};
  std::uint32_t bitrate_kbps{0};
  bool d3d_aware{false};
};

// 一档固定探针：1920x1080@30 / 8 Mbps。用固定档而不是"问它能支持多大"，
// 因为后者对硬件 MFT 要逐个试类型（每次都可能初始化一次驱动会话），得不偿失；
// 而 1080p30 正是本产品的目标档位，问它最有意义。
Probe ProbeActivate(IMFActivate* activate, bool hardware) {
  Probe probe{};
  probe.name = FriendlyName(activate);
  probe.hardware = hardware;
  probe.d3d_aware = AttrU32(activate, MF_SA_D3D11_AWARE, 0) != 0;

  ComPtr<IMFTransform> transform;
  IMFTransform* raw = nullptr;
  if (FAILED(activate->ActivateObject(IID_PPV_ARGS(&raw))) || raw == nullptr) {
    probe.reason = "activate_failed";
    return probe;
  }
  transform.Attach(raw);
  if (!IsOk(mf_detail::ConfigureSyncTransform(transform.Get()))) {
    probe.reason = "async_unlock_failed";
    return probe;
  }

  ComPtr<IMFMediaType> media_type;
  if (FAILED(::MFCreateMediaType(media_type.GetAddressOf())) || media_type == nullptr) {
    probe.reason = "mfcratemediatype_failed";
    return probe;
  }
  probe.width = 1920;
  probe.height = 1080;
  probe.fps = 30;
  probe.bitrate_kbps = 8000;
  HRESULT hr = media_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
  if (SUCCEEDED(hr)) {
    hr = media_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
  }
  if (SUCCEEDED(hr)) {
    hr = media_type->SetUINT32(MF_MT_AVG_BITRATE, probe.bitrate_kbps * 1000u);
  }
  if (SUCCEEDED(hr)) {
    hr = media_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  }
  if (SUCCEEDED(hr)) {
    hr = ::MFSetAttributeSize(media_type.Get(), MF_MT_FRAME_SIZE, probe.width, probe.height);
  }
  if (SUCCEEDED(hr)) {
    hr = ::MFSetAttributeRatio(media_type.Get(), MF_MT_FRAME_RATE, probe.fps, 1);
  }
  if (SUCCEEDED(hr)) {
    hr = ::MFSetAttributeRatio(media_type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  }
  if (SUCCEEDED(hr)) {
    hr = transform->SetOutputType(0, media_type.Get(), 0);
  }
  if (FAILED(hr)) {
    probe.reason = "set_output_type_1080p30_failed";
    return probe;
  }

  ComPtr<ICodecAPI> api;
  ComPtr<ICodecAPI> codec_api;
  if (SUCCEEDED(transform.As(&codec_api)) && codec_api) {
    api = codec_api;
  }

  // GOP：设 + 回读。回读成功且数值一致才叫 gop_ctl=1（"接受设置"），
  // 真实间距仍由会话里的 measured= 判定，这两个数不能互相冒充。
  const GUID gop_key = CODECAPI_AVEncMPVGOPSize;
  if (CodecApiSupports(api.Get(), gop_key)) {
    VARIANT value;
    ::VariantInit(&value);
    value.vt = VT_UI4;
    value.ulVal = 60;
    const HRESULT set_hr = api->SetValue(&gop_key, &value);
    ::VariantClear(&value);
    VARIANT readback;
    ::VariantInit(&readback);
    const HRESULT get_hr = api->GetValue(&gop_key, &readback);
    if (SUCCEEDED(get_hr) && readback.vt == VT_UI4) {
      probe.gop_readback = readback.ulVal;
    }
    ::VariantClear(&readback);
    probe.gop_ctl = SUCCEEDED(set_hr) && SUCCEEDED(get_hr) && probe.gop_readback == 60;
  }

  probe.low_latency = CodecApiSupports(api.Get(), CODECAPI_AVEncCommonLowLatency);
  probe.bframes_zero = CodecApiSupports(api.Get(), CODECAPI_AVEncMPVDefaultBPictureCount);
  probe.realtime = CodecApiSupports(api.Get(), CODECAPI_AVEncCommonRealTime);
  probe.usable = true;
  return probe;
}

void PrintProbe(const Probe& probe, const char* enum_name) {
  const char* name = probe.name.empty() ? "unknown" : probe.name.c_str();
  if (!probe.usable) {
    std::printf("encoder_cap name=%s enum=%s hardware=%d usable=0 reason=%s\n", name,
                enum_name, probe.hardware ? 1 : 0, probe.reason);
    return;
  }
  std::printf(
      "encoder_cap name=%s enum=%s hardware=%d usable=1 kind=%s mode=%ux%u@%u bitrate_kbps=%u "
      "gop_ctl=%d gop_requested=60 gop_readback=%u low_latency=%d bframes_ctl=%d realtime=%d "
      "d3d11_aware=%d\n",
      name, enum_name, probe.hardware ? 1 : 0,
      EncoderKindName(probe.hardware ? EncoderKind::MfHardware : EncoderKind::MfSoftware),
      probe.width, probe.height, probe.fps, probe.bitrate_kbps, probe.gop_ctl ? 1 : 0,
      probe.gop_readback, probe.low_latency ? 1 : 0, probe.bframes_zero ? 1 : 0,
      probe.realtime ? 1 : 0, probe.d3d_aware ? 1 : 0);
}

// 枚举一组候选并逐个真激活。析构即释放 IMFActivate 与枚举数组 —— 漏掉一处就是
// 一次 COM 泄漏，而这类泄漏在长驻宿主里会累积成"跑一晚上就起不来编码器"。
std::vector<Probe> ProbeSet(UINT32 flags, bool hardware) {
  std::vector<Probe> probes;
  MFT_REGISTER_TYPE_INFO input_info{MFMediaType_Video, MFVideoFormat_NV12};
  MFT_REGISTER_TYPE_INFO output_info{MFMediaType_Video, MFVideoFormat_H264};
  IMFActivate** activations = nullptr;
  UINT32 count = 0;
  const HRESULT hr =
      ::MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, &input_info, &output_info, &activations, &count);
  if (FAILED(hr) || activations == nullptr) {
    return probes;
  }
  for (UINT32 index = 0; index < count; ++index) {
    probes.push_back(ProbeActivate(activations[index], hardware));
    activations[index]->Release();
  }
  ::CoTaskMemFree(activations);
  return probes;
}

}  // namespace

void LogEncoderCandidates() {
  if (!IsOk(mf_detail::AcquireMf())) {
    std::printf("encoder_cap_skip reason=media_foundation_unavailable\n");
    std::fflush(stdout);
    return;
  }
  // 硬件侧带 MFT_ENUM_FLAG_HARDWARE：不带这个标志时 MFTEnumEx 给的是系统默认（软件）MFT。
  // 软件侧用 SYNCMFT|SORTANDFILTER，与真实编码路径（ActivateSyncTransform）同一口径。
  const std::vector<Probe> hardware =
      ProbeSet(MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, true);
  for (const Probe& probe : hardware) {
    PrintProbe(probe, "hardware");
  }
  if (hardware.empty()) {
    std::printf("encoder_cap_skip hardware=1 reason=mft_enum_hardware_empty\n");
  }
  // 默认枚举（真正决定 --encoder mf_software 走到哪个 MFT 的那一趟）。同名也照报：
  // Windows 自带的 "H264 Encoder MFT" 会同时出现在两趟里，把它当重复丢掉，
  // 就会得出"本机没有软件编码器"这种假结论。
  const std::vector<Probe> software =
      ProbeSet(MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, false);
  for (const Probe& probe : software) {
    PrintProbe(probe, "default");
  }
  if (software.empty()) {
    std::printf("encoder_cap_skip default=1 reason=mft_enum_default_empty\n");
  }
  std::fflush(stdout);
}

}  // namespace media
}  // namespace nycdesk
