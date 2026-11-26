// Linux 软件 H.264 编码器实现（OpenH264）。接口语义见 nycdesk/media/encoder.hpp，
// 后端选型理由见 encoder_openh264.hpp。
//
// 三处与 Windows 侧 `encoder_mf.cpp` 刻意对齐的口径（两边不一致会让「Linux 画面比
// Windows 差」变成没法归因的猜测）：
//   1. 输入只吃 BGRA8 + stride 字节数，内部转 I420（色彩公式来自 common 的 BgraToNv12，
//      这里只做 UV 去交错，不含任何自己的色彩数学）；
//   2. 输出 Annex-B，关键帧**必须**自带 SPS/PPS —— 缺了就前置上一次看到的参数集，
//      而不是把 has_sps_pps 猜成 true；
//   3. Configure 幂等、Shutdown 幂等、TakePacket 的指针只保活到下一次 Encode。
//
// 为什么 bEnableFrameSkip = true（实测教训）：openh264 对 RC_BITRATE_MODE 只在允许跳帧时
// 才真的控码率 —— 关掉它库会打一条 "bitrate can't be controlled ... without enabling
// skip frame"，然后按固定 QP 出流，码率随画面复杂度乱跑。所以「不许丢帧」这个直觉在
// openh264 上等价于「没有码控」，而码控是本任务的交付项之一。
//
// 跳帧的代价必须接住，不许假装没发生：
//   * Encode 返回 Ok 但**没有包**（eFrameType == videoFrameTypeSkip），调用方必须容忍；
//   * 包的 frame_id 只在真正出包时自增，所以对账口径是「出包序号连续」，不是「等于喂入帧数」；
//   * MediaStats.frames_encoded 只统计真的出了包的帧，因此 frames_captured - frames_encoded
//     就是「编码器跳掉的帧」——这个差值有意义，别把它当计数器漂移去修。

#include "encoder_openh264.hpp"

#include <wels/codec_api.h>

#include <cstring>
#include <deque>
#include <memory>
#include <utility>
#include <new>
#include <vector>

#include "nycdesk/media/annexb.hpp"
#include "nycdesk/media/color_convert.hpp"
#include "nycdesk/media/encoder.hpp"

namespace nycdesk {
namespace media {
namespace {

// OpenH264 的返回码 → 本项目 Status。口径与 MF 的 HRESULT 映射同性质：
// 「参数不合法」与「这台机器不支持」必须分开，否则上层会把配置错误当成能力缺失重试。
Status FromWels(int rc) noexcept {
  switch (rc) {
    case cmResultSuccess:
      return Status::Ok;
    case cmInitParaError:
      return Status::InvalidArgument;
    case cmUnsupportedData:
      return Status::NotSupported;
    case cmMallocMemeError:
      return Status::Internal;
    case cmInitExpected:
      return Status::Internal;  // 调用顺序错了：是我们的 bug，不是环境问题
    default:
      return Status::Internal;
  }
}

// 一次性句柄：WelsCreateSVCEncoder 出来的对象必须 Uninitialize 后再 Destroy，
// 少一步会在进程退出时留下未释放的内部线程池。
class EncoderHandle {
 public:
  EncoderHandle() = default;
  ~EncoderHandle() { Reset(); }

  EncoderHandle(const EncoderHandle&) = delete;
  EncoderHandle& operator=(const EncoderHandle&) = delete;

  Status Create() {
    Reset();
    if (WelsCreateSVCEncoder(&api_) != 0 || api_ == nullptr) {
      api_ = nullptr;
      return Status::NotSupported;  // 库起来了但建不出编码器：如实报不支持
    }
    return Status::Ok;
  }

  void Reset() noexcept {
    if (api_ != nullptr) {
      api_->Uninitialize();
      WelsDestroySVCEncoder(api_);
      api_ = nullptr;
    }
  }

  ISVCEncoder* get() const noexcept { return api_; }

 private:
  ISVCEncoder* api_{nullptr};
};

// 把 common 的 NV12 结果摊成 I420（U/V 去交错）。为什么不用现成的 BgraToI420：
// common 只承诺 NV12（color_convert.hpp 写明「Windows 的 MF 与 Linux 的 VAAPI 都需要 NV12」），
// 为一个后端再加一个色彩函数会让两条公式各自漂移；而 NV12→I420 只是**排布**搬运，
// 不涉及任何系数，放在这里不会产生第二份色彩口径。
void Nv12ToI420(const std::uint8_t* nv12, std::uint8_t* i420, std::uint32_t width,
                std::uint32_t height) noexcept {
  const std::size_t luma = static_cast<std::size_t>(width) * height;
  const std::size_t chroma = luma / 4;
  std::memcpy(i420, nv12, luma);
  const std::uint8_t* uv = nv12 + luma;
  std::uint8_t* u_plane = i420 + luma;
  std::uint8_t* v_plane = i420 + luma + chroma;
  for (std::uint32_t row = 0; row < height / 2; ++row) {
    const std::uint8_t* src = uv + static_cast<std::size_t>(row) * width;
    std::uint8_t* u = u_plane + static_cast<std::size_t>(row) * (width / 2);
    std::uint8_t* v = v_plane + static_cast<std::size_t>(row) * (width / 2);
    for (std::uint32_t col = 0; col < width / 2; ++col) {
      u[col] = src[col * 2];
      v[col] = src[col * 2 + 1];
    }
  }
}

// 从一段 Annex-B 里把 SPS/PPS 两个 NAL 原样抄出来（含起始码）。
//
// 为什么需要：openh264 在同一个包里给出 SPS/PPS+IDR，但**改码率或重建编码器之后**的
// 第一帧是否仍带参数集取决于内部策略，不能假定。抄一份下来，遇到「IDR 但没带参数集」
// 就前置上去 —— 与 MF 侧读 MF_MT_MPEG_SEQUENCE_HEADER 的做法同一个目的。
std::size_t CopyParameterSets(const std::uint8_t* data, std::size_t size,
                              std::vector<std::uint8_t>* out) {
  if (data == nullptr || out == nullptr) {
    return 0;
  }
  out->clear();
  std::size_t index = 0;
  while (index + 3 <= size) {
    if (!(data[index] == 0 && data[index + 1] == 0 && data[index + 2] == 1)) {
      ++index;
      continue;
    }
    const std::size_t nal_start = index;
    std::size_t nal_end = size;
    for (std::size_t probe = index + 3; probe + 3 <= size; ++probe) {
      if (data[probe] == 0 && data[probe + 1] == 0 && data[probe + 2] == 1) {
        nal_end = probe;
        break;
      }
    }
    const std::uint8_t type = static_cast<std::uint8_t>(data[index + 3] & 0x1Fu);
    if (type == 7 || type == 8) {
      out->insert(out->end(), data + nal_start, data + nal_end);
    }
    index = nal_end;
  }
  return out->size();
}

// 屏幕分享场景的编码参数。Open 与能力探针共用这一份 —— 两份必然漂移，
// 而漂移后的表现是「探针说 4K 能起来、真 Configure 起来不了」。
void FillParams(const EncoderConfig& config, ISVCEncoder* api, SEncParamExt* params) {
  api->GetDefaultParams(params);
  params->iUsageType = SCREEN_CONTENT_REAL_TIME;
  params->iPicWidth = static_cast<int>(config.width);
  params->iPicHeight = static_cast<int>(config.height);
  params->iTargetBitrate = static_cast<int>(config.target_bitrate_kbps) * 1000;
  params->iMaxBitrate = static_cast<int>(config.max_bitrate_kbps) * 1000;
  params->iRCMode = RC_BITRATE_MODE;
  params->fMaxFrameRate = static_cast<float>(config.fps);
  params->iTemporalLayerNum = 1;
  params->iSpatialLayerNum = 1;
  params->uiIntraPeriod = config.keyframe_interval;
  params->iNumRefFrame = 1;
  // 1 = 「不要内部多线程」：单线程时 EncodeFrame 同步产出码流，TakePacket 严格 1:1，
  // 上层对账（出包序号）才有意义；多线程会让输出顺序与输入的对应关系变成概率问题。
  params->iMultipleThreadIdc = 1;
  // 必须开：不开就没有码率控制（理由见文件头）。
  params->bEnableFrameSkip = true;
  params->bEnableDenoise = false;
  // 这两项对 SCREEN_CONTENT_REAL_TIME 不被支持，openh264 会在每次 Initialize 时
  // 往 stderr 打一条 Warning。显式关掉，免得宿主日志里每建一次编码器就多两条噪音。
  params->bEnableAdaptiveQuant = false;
  params->bEnableBackgroundDetection = false;
  // 场景切换检测保留：屏幕内容突然整屏变（切全屏/换桌面）时它会让编码器自己出 IDR，
  // 这比等到下一个 GOP 更省事，也不破坏「关键帧必带参数集」的约定。
  params->bEnableSceneChangeDetect = true;

  SSpatialLayerConfig& layer = params->sSpatialLayers[0];
  layer.iVideoWidth = params->iPicWidth;
  layer.iVideoHeight = params->iPicHeight;
  layer.fFrameRate = params->fMaxFrameRate;
  layer.iSpatialBitrate = params->iTargetBitrate;
  layer.iMaxSpatialBitrate = params->iMaxBitrate;
  layer.uiProfileIdc = PRO_BASELINE;  // 8 bit 4:2:0 且无 B 帧：任何对端解码器都吃
  layer.iDLayerQp = 26;               // 首帧起点（之后由码控接管）
}

// 包元数据。字节本体放在另一个队列里，两个队列同序推进：这样「队列里有什么」与
// 「这个包多大」不会出现两处真相（把 bytes 塞进结构体里再 move，就会有两份 data 指针）。
// I420 要求宽高为偶数：向下取偶（与 color_convert 同规则），取偶后为 0 说明输入非法。
// 单独成函数是为了让 Configure 只剩「该不该重建」这一件事。
bool EvenSized(const EncoderConfig& in, EncoderConfig* out) {
  out->width = static_cast<std::uint16_t>(in.width & ~1u);
  out->height = static_cast<std::uint16_t>(in.height & ~1u);
  return out->width >= 2 && out->height >= 2;
}

struct PacketMeta {
  std::uint64_t pts_us{0};
  std::uint32_t frame_id{0};
  std::uint8_t nals{0};
  bool keyframe{false};
  bool has_sps_pps{false};
};

class OpenH264Encoder final : public VideoEncoder {
 public:
  OpenH264Encoder() = default;
  ~OpenH264Encoder() override { Shutdown(); }

  OpenH264Encoder(const OpenH264Encoder&) = delete;
  OpenH264Encoder& operator=(const OpenH264Encoder&) = delete;

  Status Configure(const EncoderConfig& config) override;
  Status SetTargetBitrate(std::uint32_t kbps) override;
  Status RequestKeyframe() override;
  Status Encode(ByteSpan bgra, std::uint32_t stride, std::uint64_t pts_us) override;
  Status TakePacket(EncodedPacket* out) override;
  // 品牌真名：Linux 的软件编码器是 OpenH264，不是 Media Foundation 的软件 MFT。
  // 日志里的 encoder= 从 kind 拼出来（common 的 EncoderKindName），本层不自带名字表。
  EncoderKind kind() const override { return EncoderKind::OpenH264; }
  EncoderCaps caps() const override;
  void Shutdown() override;

 private:
  // 建/重建编码器实例并配好输入格式。Configure 的「重配」= 重建，语义与 MF 的
  // FLUSH+重设输出类型等价：未取出的包全部作废，下一次 Encode 出 IDR。
  Status Rebuild(const EncoderConfig& config);
  bool SameAsCurrent(const EncoderConfig& config) const noexcept;
  void DropQueues();

  EncoderHandle encoder_;
  EncoderConfig config_{};
  std::vector<std::uint8_t> nv12_;
  std::vector<std::uint8_t> i420_;
  std::vector<std::uint8_t> sequence_header_;
  std::deque<std::vector<std::uint8_t>> payloads_;
  std::deque<PacketMeta> metas_;
  std::vector<std::uint8_t> delivery_;  // 已交付包：保活到下一次 Encode（契约如此）
  bool configured_{false};
  bool shutdown_{false};
  std::uint32_t next_frame_id_{0};
};

bool OpenH264Encoder::SameAsCurrent(const EncoderConfig& config) const noexcept {
  return configured_ && config.width == config_.width && config.height == config_.height &&
         config.fps == config_.fps && config.target_bitrate_kbps == config_.target_bitrate_kbps &&
         config.max_bitrate_kbps == config_.max_bitrate_kbps &&
         config.keyframe_interval == config_.keyframe_interval;
}

void OpenH264Encoder::DropQueues() {
  encoder_.Reset();
  payloads_.clear();
  metas_.clear();
  delivery_.clear();
  configured_ = false;
}

Status OpenH264Encoder::Rebuild(const EncoderConfig& config) {
  DropQueues();
  config_ = config;

  Nv12Layout layout;
  if (!ComputeNv12Layout(config_.width, config_.height, &layout)) {
    return Status::InvalidArgument;
  }
  nv12_.assign(layout.size, 0);
  i420_.assign(static_cast<std::size_t>(config_.width) * config_.height * 3u / 2u, 0);

  const Status created = encoder_.Create();
  if (!IsOk(created)) {
    return created;
  }
  ISVCEncoder* api = encoder_.get();
  SEncParamExt params;
  FillParams(config_, api, &params);
  const Status initialized = FromWels(api->InitializeExt(&params));
  if (!IsOk(initialized)) {
    DropQueues();
    return initialized;
  }

  // ENCODER_OPTION_DATAFORMAT 只能在 InitializeExt **之后**设：初始化前设会返回
  // cmInitExpected（实测 4）而不是「设置了但被忽略」。默认格式恰好就是 I420，
  // 但依赖默认值意味着换库版本时可能变成「喂 I420、库按别的格式解释」——画面整块错色，
  // 而码流看起来完全合法。所以显式设一次并检查返回值。
  int format = videoFormatI420;
  if (api->SetOption(ENCODER_OPTION_DATAFORMAT, &format) != cmResultSuccess) {
    DropQueues();
    return Status::NotSupported;
  }
  configured_ = true;
  return Status::Ok;
}

Status OpenH264Encoder::Configure(const EncoderConfig& config) {
  if (shutdown_) {
    return Status::Internal;
  }
  const Status valid = ValidateEncoderConfig(config);
  if (!IsOk(valid)) {
    // 尺寸/码率/编码组合的合法性由 common 的策略层定义；平台层只执行。
    return valid;
  }
  EncoderConfig normalized;
  if (!EvenSized(config, &normalized)) {
    return Status::InvalidArgument;
  }
  if (SameAsCurrent(normalized)) {
    return Status::Ok;  // 幂等：重配会把已经排队的包丢掉，能不重配就不重配
  }
  return Rebuild(normalized);
}

Status OpenH264Encoder::Encode(ByteSpan bgra, std::uint32_t stride, std::uint64_t pts_us) {
  if (shutdown_) {
    return Status::Internal;
  }
  if (!configured_ || encoder_.get() == nullptr) {
    return Status::Internal;  // 契约：Configure 之前调用是调用方用错
  }
  const std::uint32_t row_bytes = static_cast<std::uint32_t>(config_.width) * 4u;
  if (bgra.data == nullptr || stride < row_bytes ||
      bgra.size < static_cast<std::size_t>(stride) * config_.height) {
    return Status::InvalidArgument;
  }
  // 契约：上一次 TakePacket 的指针只保证到本次调用为止。
  delivery_.clear();

  // 色彩转换走 common（BT.601 limited），本文件只搬 UV 排布。
  const Status converted =
      BgraToNv12(bgra, stride, config_.width, config_.height, nv12_.data(), nv12_.size());
  if (!IsOk(converted)) {
    return converted;
  }
  Nv12ToI420(nv12_.data(), i420_.data(), config_.width, config_.height);

  SSourcePicture picture;
  std::memset(&picture, 0, sizeof(picture));
  picture.iColorFormat = videoFormatI420;
  picture.iPicWidth = static_cast<int>(config_.width);
  picture.iPicHeight = static_cast<int>(config_.height);
  picture.iStride[0] = static_cast<int>(config_.width);
  picture.iStride[1] = static_cast<int>(config_.width / 2);
  picture.iStride[2] = static_cast<int>(config_.width / 2);
  picture.pData[0] = i420_.data();
  picture.pData[1] = i420_.data() + static_cast<std::size_t>(config_.width) * config_.height;
  picture.pData[2] = i420_.data() + static_cast<std::size_t>(config_.width) * config_.height * 5u / 4u;
  picture.uiTimeStamp = static_cast<long long>(pts_us / 1000u);  // openh264 只到毫秒

  SFrameBSInfo info;
  std::memset(&info, 0, sizeof(info));
  const Status encoded = FromWels(encoder_.get()->EncodeFrame(&picture, &info));
  if (!IsOk(encoded)) {
    return encoded;
  }
  if (info.eFrameType == videoFrameTypeSkip || info.iLayerNum <= 0) {
    // 跳帧是码控的正常结果（见文件头）：返回 Ok 表示「这一帧被编码器吞掉」，
    // 上层靠出包数量对账，不许编一个空包冒充一帧。
    return Status::Ok;
  }

  std::vector<std::uint8_t> payload;
  for (int layer = 0; layer < info.iLayerNum; ++layer) {
    const SLayerBSInfo& layer_info = info.sLayerInfo[layer];
    std::size_t bytes = 0;
    for (int nal = 0; nal < layer_info.iNalCount; ++nal) {
      bytes += static_cast<std::size_t>(layer_info.pNalLengthInByte[nal]);
    }
    if (layer_info.pBsBuf == nullptr || bytes == 0) {
      continue;  // 该层只有长度表没有数据：不是错误，跳过
    }
    payload.insert(payload.end(), layer_info.pBsBuf, layer_info.pBsBuf + bytes);
  }
  if (payload.empty()) {
    return Status::Ok;
  }

  const AnnexBNalStats first_pass = ScanAnnexB(payload.data(), payload.size());
  if (first_pass.sps && first_pass.pps) {
    CopyParameterSets(payload.data(), payload.size(), &sequence_header_);
  } else if (first_pass.idr && !sequence_header_.empty()) {
    // IDR 没带参数集：前置上一次的 SPS/PPS，否则对端（尤其是中途加入的主控端）
    // 解不出这张 IDR，表现为「花屏且永不恢复」。
    std::vector<std::uint8_t> patched(sequence_header_);
    patched.insert(patched.end(), payload.begin(), payload.end());
    payload.swap(patched);
  }

  const AnnexBNalStats stats = ScanAnnexB(payload.data(), payload.size());
  PacketMeta meta;
  meta.pts_us = pts_us;
  meta.frame_id = next_frame_id_++;
  meta.keyframe = info.eFrameType == videoFrameTypeIDR || stats.idr;
  meta.nals = static_cast<std::uint8_t>(stats.start_codes > 255 ? 255 : stats.start_codes);
  meta.has_sps_pps = stats.sps && stats.pps;
  payloads_.push_back(std::move(payload));
  metas_.push_back(meta);
  return Status::Ok;
}

Status OpenH264Encoder::TakePacket(EncodedPacket* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (shutdown_) {
    return Status::Internal;
  }
  if (payloads_.empty()) {
    return Status::NotFound;  // 「现在没有」不是错误
  }
  delivery_ = std::move(payloads_.front());
  const PacketMeta meta = metas_.front();
  payloads_.pop_front();
  metas_.pop_front();
  out->data = delivery_.data();
  out->size = delivery_.size();
  out->keyframe = meta.keyframe;
  out->pts_us = meta.pts_us;
  out->frame_id = meta.frame_id;
  out->nals = meta.nals;
  out->has_sps_pps = meta.has_sps_pps;
  return Status::Ok;
}

Status OpenH264Encoder::SetTargetBitrate(std::uint32_t kbps) {
  if (shutdown_) {
    return Status::Internal;
  }
  if (kbps == 0) {
    return Status::InvalidArgument;
  }
  if (!configured_ || encoder_.get() == nullptr) {
    config_.target_bitrate_kbps = kbps;  // 还没建：记下来，Configure 时生效
    return Status::Ok;
  }
  if (kbps == config_.target_bitrate_kbps) {
    return Status::Ok;
  }
  SBitrateInfo info{SPATIAL_LAYER_ALL, static_cast<int>(kbps) * 1000};
  const Status changed = FromWels(encoder_.get()->SetOption(ENCODER_OPTION_BITRATE, &info));
  if (!IsOk(changed)) {
    // 不改 config_：报出去的「当前码率」必须与编码器实际在用的值一致。
    return changed;
  }
  config_.target_bitrate_kbps = kbps;
  // 码率突变后解码器侧的平均运动补偿会偏，强制一张 IDR 让它重新对齐（MF 侧同理）。
  (void)RequestKeyframe();
  return Status::Ok;
}

Status OpenH264Encoder::RequestKeyframe() {
  if (shutdown_) {
    return Status::Internal;
  }
  if (!configured_ || encoder_.get() == nullptr) {
    return Status::NotFound;
  }
  if (encoder_.get()->ForceIntraFrame(true) != cmResultSuccess) {
    return Status::NotSupported;
  }
  return Status::Ok;
}

EncoderCaps OpenH264Encoder::caps() const {
  if (shutdown_ || !configured_) {
    return EncoderCaps{};
  }
  EncoderCaps result{};
  result.h264 = true;
  result.h265 = false;
  result.av1 = false;
  result.hardware = false;  // OpenH264 是纯软件实现，不谎报硬编
  result.max_width = config_.width;
  result.max_height = config_.height;
  return result;
}

void OpenH264Encoder::Shutdown() {
  if (shutdown_) {
    return;
  }
  shutdown_ = true;
  DropQueues();
  nv12_.clear();
  i420_.clear();
  sequence_header_.clear();
}

// 探针用的最小初始化：只回答「这个分辨率在这台机器上起不起得来」。
bool SizeInitializes(std::uint32_t width, std::uint32_t height) {
  EncoderHandle handle;
  if (!IsOk(handle.Create())) {
    return false;
  }
  EncoderConfig probe;
  probe.width = static_cast<std::uint16_t>(width);
  probe.height = static_cast<std::uint16_t>(height);
  probe.fps = 30;
  probe.target_bitrate_kbps = 4000;
  probe.max_bitrate_kbps = 6000;
  probe.keyframe_interval = 60;
  SEncParamExt params;
  FillParams(probe, handle.get(), &params);
  return handle.get()->InitializeExt(&params) == cmResultSuccess;
}

// 从大到小试，返回第一个能初始化的尺寸；(0,0) 表示一个都不行。
// 档位与 MF 探针一致，方便跨端对比「同一台机器的编码上限」。
std::pair<std::uint32_t, std::uint32_t> LargestSupportedSize() {
  static constexpr std::uint32_t kSizes[][2] = {
      {4096, 2304}, {3840, 2160}, {2560, 1600}, {1920, 1088}, {1280, 720}};
  for (const auto& size : kSizes) {
    if (SizeInitializes(size[0], size[1])) {
      return {size[0], size[1]};
    }
  }
  return {0, 0};
}

}  // namespace
}  // namespace media

namespace linux_media {

media::EncoderCaps ProbeOpenH264Caps() {
  // 静态初始化保证只探测一次（C++11 起线程安全）：探测要真建编码器，别每帧 QueryCaps 都跑一遍。
  static const media::EncoderCaps probed = []() {
    media::EncoderCaps result{};
    media::EncoderHandle handle;
    if (!IsOk(handle.Create())) {
      return result;  // 库都建不起来：什么都不报，不猜
    }
    result.hardware = false;
    // 报回去的是**下界**：能配到这么大不等于能配到更大。
    const auto largest = media::LargestSupportedSize();
    result.max_width = largest.first;
    result.max_height = largest.second;
    // 连 1280×720 都起不来就不要报「支持 H.264」再在上层失败。
    result.h264 = largest.first != 0;
    return result;
  }();
  return probed;
}

}  // namespace linux_media

namespace media {

Status CreateVideoEncoder(const EncoderConfig& config, VideoEncoder** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  std::unique_ptr<OpenH264Encoder> candidate(new (std::nothrow) OpenH264Encoder());
  if (candidate == nullptr) {
    return Status::Internal;
  }
  const Status configured = candidate->Configure(config);
  if (!IsOk(configured)) {
    return configured;  // 失败时不许交出一个半死的实例
  }
  *out = candidate.release();
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
