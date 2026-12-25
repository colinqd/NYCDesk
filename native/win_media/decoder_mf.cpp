// Windows Media Foundation H.264 解码器实现（P1：同步 MFT，NV12 输出）。
//
// 实现要点与「为什么这样做」：
//   * 枚举：优先 `MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER`。同步 MFT 的
//     ProcessInput/ProcessOutput 不需要事件循环；个别系统上该过滤会返回 0 个，于是回退
//     `MFT_ENUM_FLAG_ALL`（文档明确 SORTANDFILTER 不能与 ALL 组合，所以回退时只带 ALL）。
//   * 异步 MFT 解锁：若拿到的 MFT 带 MF_TRANSFORM_ASYNC，就在其属性存储上写
//     `MF_TRANSFORM_ASYNC_UNLOCK = TRUE` 解锁，把它当同步 MFT 用（写 FALSE 等于没解锁，
//     SetInputType 会回 MF_E_TRANSFORM_ASYNC_LOCKED）；否则必须实现事件泵。
//   * 输入是 Annex-B（可能含 SPS/PPS，可能多 NAL），输出统一协商成 NV12。
//     解码器在流中途遇到新的 SPS/PPS 会自己重新同步；我们只负责原样喂字节。
//   * 输出缓冲的 pitch：MF 的 H.264 解码器通常给 IMF2DBuffer，用 Lock2D 能拿到真实行距；
//     没有 2D 接口时退化为「连续缓冲 + stride=width」，并用当前长度反推对齐高度，
//     这样 UV 平面偏移仍然正确。最终统一复制成「Y 紧接 UV、stride=width」的紧密 NV12，
//     满足 DecodedFrame 的契约（stride 表示 Y 行字节数，UV 紧随其后且 stride 相同）。
//   * Decode/TakeFrame 都是非阻塞的；Flush 发 `MFT_MESSAGE_COMMAND_DRAIN` 排空延迟帧，
//     下一次 Decode 先 `COMMAND_FLUSH` + BEGIN_STREAMING/START_OF_STREAM 重新开始。
//   * 错误码：所有 HRESULT 都经 FromHr 翻成唯一的 Status 枚举；原始值保存在 last_hresult_，
//     失败时同时写 OutputDebugString（公共 Status 只有 8 个值，不新造错误码）。

#include "mf_common.hpp"

#include <cstring>
#include <deque>
#include <new>
#include <utility>
#include <vector>

#include "nycdesk/media/annexb.hpp"
#include "nycdesk/media/decoder.hpp"

namespace nycdesk {
namespace media {
namespace {

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------------------
// 解码器实现
// ---------------------------------------------------------------------------
struct FrameStorage {
  std::vector<std::uint8_t> bytes;  // 紧密 NV12：Y (width*height) 后接 UV (width*height/2)
  std::uint32_t width{0};
  std::uint32_t height{0};
  bool keyframe{false};
  std::uint64_t pts_us{0};
};

class MfH264Decoder final : public VideoDecoder {
 public:
  MfH264Decoder() = default;
  ~MfH264Decoder() override { Shutdown(); }

  MfH264Decoder(const MfH264Decoder&) = delete;
  MfH264Decoder& operator=(const MfH264Decoder&) = delete;

  Status Configure(const DecoderConfig& config) override;
  Status Decode(ByteSpan annexb, std::uint64_t pts_us) override;
  Status TakeFrame(DecodedFrame* out) override;
  Status Flush() override;
  EncoderCaps caps() const override;
  void Shutdown() override;

 private:
  Status Open();
  Status ApplyInputType();
  Status ApplyOutputType();
  Status EnsureOutputSample(DWORD mft_cb_size);
  Status CopyFrame(IMFSample* sample);
  Status PumpOutput();
  void DrainOutputs();
  Status RestartStream();
  void NoteHr(const char* stage, long hr);

  ComPtr<IMFTransform> transform_;
  ComPtr<IMFSample> output_sample_;
  ComPtr<IMFMediaBuffer> output_buffer_;
  DWORD output_capacity_{0};

  DecoderConfig config_{};
  std::uint32_t coded_width_{0};
  std::uint32_t coded_height_{0};
  std::uint32_t width_{0};
  std::uint32_t height_{0};
  std::uint32_t crop_x_{0};
  std::uint32_t crop_y_{0};

  std::deque<FrameStorage> frames_;    // 尚未被 TakeFrame 取走
  std::deque<FrameStorage> delivered_;  // 已交付，保活到下一次 Decode
  std::deque<std::uint64_t> pending_pts_;
  std::deque<bool> pending_keys_;

  bool configured_{false};
  bool shutdown_{false};
  bool output_ready_{false};
  bool needs_restart_{false};
  long last_hresult_{0};
};

void MfH264Decoder::NoteHr(const char* stage, long hr) {
  mf_detail::NoteHr("decoder_mf", stage, hr, &last_hresult_);
}

Status MfH264Decoder::Open() {
  const Status status = mf_detail::ActivateSyncTransform(MFT_CATEGORY_VIDEO_DECODER, MFVideoFormat_H264,
                                                         MFVideoFormat_NV12, &transform_);
  if (!IsOk(status)) {
    return status;
  }
  const Status prepared = mf_detail::ConfigureSyncTransform(transform_.Get());
  if (!IsOk(prepared)) {
    // 异步解锁失败就不能当同步用，直接判不可用，否则解码会永久 NEED_MORE_INPUT。
    transform_.Reset();
    return prepared;
  }
  return Status::Ok;
}

Status MfH264Decoder::ApplyInputType() {
  // H.264 的 SPS 决定实际尺寸；输入类型只声明「按码流解析」，不写尺寸。
  ComPtr<IMFMediaType> input_type;
  Status status = mf_detail::MakeVideoType(MFVideoFormat_H264, 0, 0, 0, &input_type);
  if (!IsOk(status)) {
    NoteHr("MFCreateMediaType(input)", E_FAIL);
    return status;
  }
  const Status applied = mf_detail::SetInputTypeVerified(transform_.Get(), input_type.Get(), "decoder_mf",
                                                         "SetInputType(H264)", &last_hresult_);
  if (!IsOk(applied)) {
    return applied;
  }
  return Status::Ok;
}

Status MfH264Decoder::ApplyOutputType() {
  ComPtr<IMFMediaType> chosen;
  bool any_type = false;
  for (DWORD index = 0; index < 64; ++index) {
    ComPtr<IMFMediaType> type;
    HRESULT hr = transform_->GetOutputAvailableType(0, index, type.GetAddressOf());
    if (hr == MF_E_NO_MORE_TYPES || hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
      break;
    }
    if (FAILED(hr)) {
      NoteHr("GetOutputAvailableType", hr);
      return FromHr(hr);
    }
    any_type = true;
    GUID subtype{};
    if (SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) && ::InlineIsEqualGUID(subtype, MFVideoFormat_NV12)) {
      chosen = type;
      break;
    }
  }
  if (!chosen) {
    // 一个类型都没有 = 解码器还没拿到 SPS；有类型但没 NV12 = 本机不支持目标格式。
    return any_type ? Status::NotSupported : Status::NotFound;
  }

  UINT32 width = 0;
  UINT32 height = 0;
  const HRESULT size_hr = ::MFGetAttributeSize(chosen.Get(), MF_MT_FRAME_SIZE, &width, &height);
  if (FAILED(size_hr) || width == 0 || height == 0 || (width & 1u) != 0 || (height & 1u) != 0) {
    return Status::NotSupported;
  }

  const HRESULT hr = transform_->SetOutputType(0, chosen.Get(), 0);
  if (FAILED(hr)) {
    NoteHr("SetOutputType(NV12)", hr);
    return FromHr(hr);
  }
  width_ = width;
  height_ = height;
  coded_width_ = width;
  coded_height_ = height;
  crop_x_ = 0;
  crop_y_ = 0;

  // 解码器输出的 MF_MT_FRAME_SIZE 可能包含宏块对齐的填充高度（1080→1088）；
  // 可见区域由 aperture 给出，必须按它裁剪，否则 PSNR 会把 8 行填充算成误差。
  MFVideoArea area{};
  UINT32 blob_size = 0;
  HRESULT aperture_hr = chosen->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,
                                        reinterpret_cast<BYTE*>(&area), sizeof(area), &blob_size);
  if (FAILED(aperture_hr)) {
    aperture_hr = chosen->GetBlob(MF_MT_GEOMETRIC_APERTURE, reinterpret_cast<BYTE*>(&area), sizeof(area),
                                  &blob_size);
  }
  if (SUCCEEDED(aperture_hr) && area.Area.cx > 0 && area.Area.cy > 0 &&
      static_cast<UINT32>(area.Area.cx) <= width && static_cast<UINT32>(area.Area.cy) <= height &&
      area.OffsetX.value >= 0 && area.OffsetY.value >= 0) {
    width_ = static_cast<std::uint32_t>(area.Area.cx);
    height_ = static_cast<std::uint32_t>(area.Area.cy);
    crop_x_ = static_cast<std::uint32_t>(area.OffsetX.value);
    crop_y_ = static_cast<std::uint32_t>(area.OffsetY.value);
  }
  output_ready_ = true;
  // 输出类型变了，旧 sample 尺寸作废。
  output_sample_.Reset();
  output_buffer_.Reset();
  output_capacity_ = 0;
  return Status::Ok;
}

Status MfH264Decoder::Configure(const DecoderConfig& config) {
  if (shutdown_) {
    return Status::Internal;
  }
  const Status valid = ValidateDecoderConfig(config);
  if (valid != Status::Ok) {
    // 编码/色度组合的合法性由 common 策略层定义；平台层只执行，不感知 profile。
    return valid;
  }
  // 解码器输出尺寸由码流 SPS 决定，max_width/max_height 只是资源预估，不用来裁剪。
  if (configured_) {
    return Status::Ok;  // 幂等
  }

  if (transform_ == nullptr) {
    const Status opened = Open();
    if (!IsOk(opened)) {
      return opened;
    }
  }

  Status status = ApplyInputType();
  if (!IsOk(status)) {
    return status;
  }
  status = ApplyOutputType();
  if (status == Status::NotSupported) {
    return status;
  }
  // NotFound = 解码器还没解析到 SPS，允许先喂码流，等到 STREAM_CHANGE 再协商。

  status = mf_detail::StartStreamingLogged(transform_.Get(), "decoder_mf", "ProcessMessage(START)",
                                           &last_hresult_);
  if (!IsOk(status)) {
    return status;
  }

  config_ = config;
  configured_ = true;
  return Status::Ok;
}

Status MfH264Decoder::EnsureOutputSample(DWORD mft_cb_size) {
  const std::size_t frame_bytes =
      static_cast<std::size_t>(coded_width_) * static_cast<std::size_t>(coded_height_) * 3u / 2u;
  DWORD needed = mft_cb_size;
  if (frame_bytes > needed && frame_bytes <= static_cast<std::size_t>(MAXDWORD)) {
    needed = static_cast<DWORD>(frame_bytes);
  }
  if (needed == 0) {
    needed = 1;
  }
  if (output_sample_ && output_buffer_ && output_capacity_ >= needed) {
    return Status::Ok;
  }
  output_sample_.Reset();
  output_buffer_.Reset();
  output_capacity_ = 0;

  const Status created = mf_detail::CreateMemorySample(needed, &output_sample_, &output_buffer_);
  if (!IsOk(created)) {
    NoteHr("output sample 初始化", E_OUTOFMEMORY);
    return created;
  }
  output_capacity_ = needed;
  return Status::Ok;
}

Status MfH264Decoder::CopyFrame(IMFSample* sample) {
  if (sample == nullptr) {
    return Status::NotFound;
  }
  if (width_ == 0 || height_ == 0) {
    return Status::Internal;
  }

  ComPtr<IMFMediaBuffer> buffer;
  HRESULT hr = sample->GetBufferByIndex(0, buffer.GetAddressOf());
  if (FAILED(hr)) {
    NoteHr("GetBufferByIndex", hr);
    return FromHr(hr);
  }

  DWORD length = 0;
  hr = buffer->GetCurrentLength(&length);
  if (FAILED(hr) || length == 0) {
    return Status::NotFound;
  }

  const BYTE* base = nullptr;
  std::size_t pitch = coded_width_;
  ComPtr<IMF2DBuffer> buffer2d;
  bool locked2d = false;
  if (SUCCEEDED(buffer.As(&buffer2d)) && buffer2d) {
    BYTE* scanline0 = nullptr;
    LONG line_pitch = 0;
    if (SUCCEEDED(buffer2d->Lock2D(&scanline0, &line_pitch)) && scanline0 != nullptr && line_pitch > 0) {
      base = scanline0;
      pitch = static_cast<std::size_t>(line_pitch);
      locked2d = true;
    }
  }
  if (!locked2d) {
    BYTE* data = nullptr;
    DWORD max_length = 0;
    DWORD current_length = 0;
    hr = buffer->Lock(&data, &max_length, &current_length);
    if (FAILED(hr) || data == nullptr) {
      NoteHr("output Lock", hr);
      return FromHr(hr);
    }
    base = data;
    pitch = coded_width_;
    length = current_length;
  }
  if (pitch < coded_width_) {
    pitch = coded_width_;  // 防御：2D 行距不应小于编码宽度
  }

  // UV 平面起始：Y 平面按 pitch 对齐后紧跟其后。用总长度反推对齐高度。
  std::size_t aligned_height = coded_height_;
  const std::size_t derived = (static_cast<std::size_t>(length) * 2u) / (3u * pitch);
  if (derived > aligned_height) {
    aligned_height = derived;
  }

  FrameStorage storage;
  storage.width = width_;
  storage.height = height_;
  storage.bytes.resize(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 3u / 2u);

  std::uint8_t* dst = storage.bytes.data();
  for (std::uint32_t row = 0; row < height_; ++row) {
    const BYTE* source = base + static_cast<std::size_t>(crop_y_ + row) * pitch + crop_x_;
    std::memcpy(dst + static_cast<std::size_t>(row) * width_, source, width_);
  }
  const BYTE* uv_plane = base + aligned_height * pitch + static_cast<std::size_t>(crop_y_ / 2u) * pitch + crop_x_;
  std::uint8_t* uv_dst = dst + static_cast<std::size_t>(width_) * height_;
  for (std::uint32_t row = 0; row < height_ / 2u; ++row) {
    std::memcpy(uv_dst + static_cast<std::size_t>(row) * width_,
                uv_plane + static_cast<std::size_t>(row) * pitch, width_);
  }

  if (locked2d) {
    buffer2d->Unlock2D();
  } else {
    buffer->Unlock();
  }

  // 关键帧：优先输出样本的 CleanPoint；否则用送入时扫描到的 IDR/SPS 标记。
  bool keyframe = false;
  UINT32 clean_point = 0;
  if (SUCCEEDED(sample->GetUINT32(MFSampleExtension_CleanPoint, &clean_point))) {
    keyframe = clean_point != 0;
  }
  if (!pending_keys_.empty()) {
    keyframe = keyframe || pending_keys_.front();
    pending_keys_.pop_front();
  }

  // 时间戳：优先输出样本自带；否则用送入顺序队列的队首。
  std::uint64_t pts_us = 0;
  LONGLONG sample_time = 0;
  if (SUCCEEDED(sample->GetSampleTime(&sample_time)) && sample_time >= 0) {
    pts_us = static_cast<std::uint64_t>(sample_time / 10);
  } else if (!pending_pts_.empty()) {
    pts_us = pending_pts_.front();
  }
  if (!pending_pts_.empty()) {
    pending_pts_.pop_front();
  }

  storage.keyframe = keyframe;
  storage.pts_us = pts_us;
  frames_.push_back(std::move(storage));
  return Status::Ok;
}

Status MfH264Decoder::PumpOutput() {
  for (int attempt = 0; attempt < 4; ++attempt) {
    if (!output_ready_) {
      const Status applied = ApplyOutputType();
      if (!IsOk(applied)) {
        return applied;
      }
    }

    const mf_detail::OutputFetch fetched = mf_detail::FetchOutput(
        transform_.Get(), "decoder_mf", [this](DWORD cb_size, IMFSample** sample) -> Status {
          const Status ensured = EnsureOutputSample(cb_size);
          if (!IsOk(ensured)) {
            return ensured;
          }
          *sample = output_sample_.Get();
          return Status::Ok;
        });
    if (fetched.kind == mf_detail::OutputKind::kStreamChange) {
      output_ready_ = false;
      output_sample_.Reset();
      output_buffer_.Reset();
      output_capacity_ = 0;
      const Status applied = ApplyOutputType();
      if (!IsOk(applied)) {
        return applied;
      }
      continue;  // 类型已更新，重试一次拿帧
    }
    IMFSample* sample = nullptr;
    const Status taken = mf_detail::TakeFrameSample(&fetched, &sample);
    if (!IsOk(taken)) {
      return taken;
    }

    // 路径 B：MFT 自带 sample 时 fetched 已接管所有权（fetched 保活到 CopyFrame 结束）。
    const Status stored = CopyFrame(sample);
    if (IsOk(stored) && output_buffer_) {
      // 部分 MFT 不接受复用带非零长度的输出缓冲；产出一帧后清零，下一次仍可复用同一 sample。
      output_buffer_->SetCurrentLength(0);
    }
    return stored;
  }
  return Status::NotFound;
}

void MfH264Decoder::DrainOutputs() {
  mf_detail::DrainPending(64, [this]() { return PumpOutput(); });
}

Status MfH264Decoder::RestartStream() {
  const Status flushed = mf_detail::FlushLogged(transform_.Get(), "decoder_mf", "FLUSH(restart)",
                                                &last_hresult_);
  if (!IsOk(flushed)) {
    return flushed;
  }
  pending_pts_.clear();
  pending_keys_.clear();
  const Status restarted = mf_detail::StartStreamingLogged(transform_.Get(), "decoder_mf",
                                                           "ProcessMessage(restart)", &last_hresult_);
  if (!IsOk(restarted)) {
    return restarted;
  }
  needs_restart_ = false;
  return Status::Ok;
}

Status MfH264Decoder::Decode(ByteSpan annexb, std::uint64_t pts_us) {
  if (shutdown_) {
    return Status::Internal;
  }
  if (!configured_ || transform_ == nullptr) {
    return Status::Internal;
  }
  if (annexb.data == nullptr || annexb.size == 0) {
    return Status::InvalidArgument;
  }
  if (annexb.size > static_cast<std::size_t>(MAXDWORD)) {
    return Status::InvalidArgument;
  }
  // 契约：上一次 TakeFrame 返回的指针只保证到本次调用为止。
  delivered_.clear();

  if (needs_restart_) {
    const Status restarted = RestartStream();
    if (!IsOk(restarted)) {
      return restarted;
    }
  }

  ComPtr<IMFSample> sample;
  const Status built = mf_detail::MakeSampleFromBytes(annexb.data, annexb.size, pts_us, &sample);
  if (!IsOk(built)) {
    NoteHr("input sample 初始化", E_FAIL);
    return built;
  }

  const Status submitted = mf_detail::SubmitFrame(transform_.Get(), sample.Get(), "decoder_mf",
                                                  &last_hresult_, [this]() { DrainOutputs(); });
  if (!IsOk(submitted)) {
    return submitted;
  }

  const AnnexBNalStats stats = ScanAnnexB(annexb.data, annexb.size);
  pending_pts_.push_back(pts_us);
  pending_keys_.push_back(stats.idr || stats.sps);

  // 非阻塞：把当前能立即取到的输出搬进帧队列（不为了等输出而空转）。
  DrainOutputs();
  return Status::Ok;
}

Status MfH264Decoder::TakeFrame(DecodedFrame* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (shutdown_) {
    return Status::Internal;
  }
  if (!configured_) {
    return Status::Internal;
  }
  if (frames_.empty()) {
    return Status::NotFound;
  }

  delivered_.push_back(std::move(frames_.front()));
  frames_.pop_front();
  const FrameStorage& frame = delivered_.back();
  out->data = frame.bytes.data();
  out->size = frame.bytes.size();
  out->stride = frame.width;
  out->width = static_cast<std::uint16_t>(frame.width);
  out->height = static_cast<std::uint16_t>(frame.height);
  out->format = PixelFmt::NV12;
  out->keyframe = frame.keyframe;
  out->pts_us = frame.pts_us;
  return Status::Ok;
}

Status MfH264Decoder::Flush() {
  if (shutdown_) {
    return Status::Internal;
  }
  if (!configured_ || transform_ == nullptr) {
    return Status::Internal;
  }
  long raw_hr = 0;
  const Status drained = mf_detail::DrainCommand(transform_.Get(), &raw_hr);
  if (!IsOk(drained)) {
    NoteHr("DRAIN", raw_hr);
    return drained;
  }
  // DRAIN 之后解码器会把重排序缓冲里的帧全部吐出；不排空会卡在下次 ProcessInput。
  DrainOutputs();
  needs_restart_ = true;
  return Status::Ok;
}

EncoderCaps MfH264Decoder::caps() const {
  if (shutdown_ || !configured_ || width_ == 0 || height_ == 0) {
    return EncoderCaps{};
  }
  // 枚举时限定同步 MFT（软件解码），不谎报硬解。
  return mf_detail::SoftwareCaps(width_, height_);
}

void MfH264Decoder::Shutdown() {
  if (shutdown_) {
    return;
  }
  shutdown_ = true;
  if (transform_ != nullptr) {
    transform_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
  }
  frames_.clear();
  delivered_.clear();
  pending_pts_.clear();
  pending_keys_.clear();
  output_sample_.Reset();
  output_buffer_.Reset();
  output_capacity_ = 0;
  transform_.Reset();
  mf_detail::ReleaseMf();
}

}  // namespace

Status CreateVideoDecoder(const DecoderConfig& config, VideoDecoder** out) {
  return mf_detail::CreatePlatformInstance<VideoDecoder, MfH264Decoder>(config, out);
}

}  // namespace media
}  // namespace nycdesk
