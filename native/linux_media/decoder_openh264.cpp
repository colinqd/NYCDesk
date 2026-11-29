// 软件 H.264 解码器（OpenH264 的 ISVCDecoder）。
//
// 为什么 Linux 侧必须有它：`client_runner` 只认 `media::CreateVideoDecoder`，而 Windows 的实现
// 走 Media Foundation（native/win_media/decoder_mf.cpp）。没有这个实现，Linux 上的主控端
// 连一帧都解不出来 —— 「能连上、能收包、画面黑」正是最难查的那种假绿。
//
// 输出口径：OpenH264 给 I420（三段独立指针 + 各自 stride），接口约定是 NV12，
// 所以这里做一次 I420 → NV12 的去交错（UV 交织）。像素**不**在这里转 RGBA：
// 颜色转换在 common 的 Nv12ToRgba，渲染器按自己的需要调用（平台层不做色彩数学）。
//
// 时间戳：H.264 码流本身没有墙钟时间，pts 由会话层按到达时刻给，这里原样带回 DecodedFrame。
// `keyframe` 由解码器报的 IDR 标志决定，不靠「第一个包」这种猜测。

#include "nycdesk/media/decoder.hpp"

#include <wels/codec_api.h>

#include <cstdio>
#include <cstring>
#include <new>
#include <vector>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace media {
namespace {

class OpenH264Decoder final : public VideoDecoder {
 public:
  ~OpenH264Decoder() override { Shutdown(); }

  Status Configure(const DecoderConfig& config) override {
    const Status valid = ValidateDecoderConfig(config);
    if (!IsOk(valid)) {
      return valid;
    }
    config_ = config;
    configured_ = true;
    return Status::Ok;
  }

  Status Decode(ByteSpan annexb, std::uint64_t pts_us) override {
    if (!configured_ || shutdown_) {
      return Status::Internal;
    }
    if (IsEmpty(annexb)) {
      return Status::InvalidArgument;
    }
    const Status ensured = EnsureDecoder();
    if (!IsOk(ensured)) {
      return ensured;
    }

    unsigned char* planes[3] = {nullptr, nullptr, nullptr};
    SBufferInfo info;
    std::memset(&info, 0, sizeof(info));
    const DECODING_STATE state =
        decoder_->DecodeFrameNoDelay(annexb.data, static_cast<int>(annexb.size), planes, &info);
    if (state != dsErrorFree && (state & dsFramePending) == 0) {
      // 坏包不致命（实时流里丢一帧比断开好），但必须留证据：只在第一次打一行，
      // 否则一个损坏的码流会把日志刷满。
      if (!warned_decode_error_) {
        warned_decode_error_ = true;
        std::fprintf(stderr, "decoder_openh264: DecodeFrameNoDelay state=0x%x（后续同类错误不再打印）\n",
                     static_cast<unsigned>(state));
      }
      return Status::InvalidArgument;
    }
    if (info.iBufferStatus == 1) {
      CaptureFrame(planes, info, pts_us, ContainsIdr(annexb));
    }
    return Status::Ok;
  }

  Status TakeFrame(DecodedFrame* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    if (shutdown_) {
      return Status::Internal;
    }
    if (!has_frame_) {
      return Status::NotFound;
    }
    out->data = nv12_.data();
    out->size = nv12_.size();
    out->stride = stride_;
    out->width = width_;
    out->height = height_;
    out->format = PixelFmt::NV12;
    out->keyframe = frame_keyframe_;
    out->pts_us = frame_pts_us_;
    has_frame_ = false;
    return Status::Ok;
  }

  Status Flush() override {
    if (!configured_ || shutdown_ || decoder_ == nullptr) {
      return Status::Ok;
    }
    unsigned char* planes[3] = {nullptr, nullptr, nullptr};
    SBufferInfo info;
    std::memset(&info, 0, sizeof(info));
    (void)decoder_->FlushFrame(planes, &info);
    if (info.iBufferStatus == 1) {
      CaptureFrame(planes, info, 0, false);
    }
    return Status::Ok;
  }

  EncoderCaps caps() const override {
    EncoderCaps caps;
    caps.h264 = true;
    caps.hardware = false;  // 软件解码，不谎报
    caps.max_width = 4096;
    caps.max_height = 2304;
    return caps;
  }

  void Shutdown() override {
    if (shutdown_) {
      return;
    }
    shutdown_ = true;
    if (decoder_ != nullptr) {
      decoder_->Uninitialize();
      WelsDestroyDecoder(decoder_);
      decoder_ = nullptr;
    }
    nv12_.clear();
    has_frame_ = false;
  }

 private:
  Status EnsureDecoder() {
    if (decoder_ != nullptr) {
      return Status::Ok;
    }
    if (WelsCreateDecoder(&decoder_) != 0 || decoder_ == nullptr) {
      return Status::NotSupported;
    }
    SDecodingParam param;
    std::memset(&param, 0, sizeof(param));
    // 明确是 AVC（Annex-B）：DEFAULT 在本库的某些版本里会让 SPS/PPS 解析走保守路径，
    // 实测首个关键帧报 dsNoParamSets（0x10）。线协议只发 H.264，写死更准确。
    param.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    // 错误掩盖：丢一片比整帧不显示好（实时流的首选），与 OpenH264 官方示例同口径。
    param.eEcActiveIdc = ERROR_CON_SLICE_COPY;
    if (decoder_->Initialize(&param) != 0) {
      WelsDestroyDecoder(decoder_);
      decoder_ = nullptr;
      return Status::NotSupported;
    }
    return Status::Ok;
  }

  // 这个包里有 IDR（NAL type 5）就是关键帧。解码器不直接报「本帧是不是 IDR」，
  // 而「第一个包」这种猜测在丢包重连后是错的（重连后第一包常常是 P 帧）。
  static bool ContainsIdr(ByteSpan annexb) {
    for (std::size_t index = 0; index + 4 < annexb.size; ++index) {
      if (annexb.data[index] != 0 || annexb.data[index + 1] != 0) {
        continue;
      }
      if (annexb.data[index + 2] == 1) {
        if ((annexb.data[index + 3] & 0x1F) == 5) {
          return true;
        }
        index += 3;
      } else if (annexb.data[index + 2] == 0 && annexb.data[index + 3] == 1) {
        if (index + 4 < annexb.size && (annexb.data[index + 4] & 0x1F) == 5) {
          return true;
        }
        index += 4;
      }
    }
    return false;
  }

  void CaptureFrame(unsigned char* const planes[3], const SBufferInfo& info, std::uint64_t pts_us,
                    bool keyframe) {
    const int width = info.UsrData.sSystemBuffer.iWidth;
    const int height = info.UsrData.sSystemBuffer.iHeight;
    if (width <= 0 || height <= 0 || planes[0] == nullptr) {
      return;
    }
    const std::uint32_t even_width = static_cast<std::uint32_t>(width) & ~1u;
    const std::uint32_t even_height = static_cast<std::uint32_t>(height) & ~1u;
    const std::uint32_t y_stride = static_cast<std::uint32_t>(info.UsrData.sSystemBuffer.iStride[0]);
    const std::uint32_t uv_stride = static_cast<std::uint32_t>(info.UsrData.sSystemBuffer.iStride[1]);
    // UV 的 stride 是**色度**行宽（约为亮度的一半）：拿它跟 even_width 比会把每一个
    // 正常帧都判成非法，表现为「解码成功但一帧都取不到」——最难查的一种静默失败。
    if (even_width == 0 || even_height == 0 || y_stride < even_width || uv_stride < even_width / 2u) {
      return;
    }

    // NV12 的 stride 与 Y 相同；这里按 even_width 紧排（渲染器只认自己的 stride）。
    const std::size_t y_size = static_cast<std::size_t>(even_width) * even_height;
    nv12_.resize(y_size + y_size / 2);
    for (std::uint32_t row = 0; row < even_height; ++row) {
      std::memcpy(nv12_.data() + static_cast<std::size_t>(row) * even_width,
                  planes[0] + static_cast<std::size_t>(row) * y_stride, even_width);
    }
    std::uint8_t* uv = nv12_.data() + y_size;
    const std::uint32_t chroma_rows = even_height / 2u;
    for (std::uint32_t row = 0; row < chroma_rows; ++row) {
      const std::uint8_t* u_row = planes[1] + static_cast<std::size_t>(row) * uv_stride;
      const std::uint8_t* v_row = planes[2] + static_cast<std::size_t>(row) * uv_stride;
      std::uint8_t* out_row = uv + static_cast<std::size_t>(row) * even_width;
      for (std::uint32_t column = 0; column < even_width / 2u; ++column) {
        out_row[column * 2u] = u_row[column];
        out_row[column * 2u + 1u] = v_row[column];
      }
    }
    width_ = static_cast<std::uint16_t>(even_width);
    height_ = static_cast<std::uint16_t>(even_height);
    stride_ = even_width;
    frame_pts_us_ = pts_us;
    frame_keyframe_ = keyframe;
    has_frame_ = true;
  }

  DecoderConfig config_{};
  bool configured_{false};
  bool shutdown_{false};
  bool warned_decode_error_{false};
  ISVCDecoder* decoder_{nullptr};
  std::vector<std::uint8_t> nv12_;
  std::uint16_t width_{0};
  std::uint16_t height_{0};
  std::uint32_t stride_{0};
  std::uint64_t frame_pts_us_{0};
  bool frame_keyframe_{false};
  bool has_frame_{false};
};

}  // namespace

Status CreateVideoDecoder(const DecoderConfig& config, VideoDecoder** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  const Status valid = ValidateDecoderConfig(config);
  if (!IsOk(valid)) {
    return valid;
  }
  OpenH264Decoder* decoder = new (std::nothrow) OpenH264Decoder();
  if (decoder == nullptr) {
    return Status::Internal;
  }
  const Status configured = decoder->Configure(config);
  if (!IsOk(configured)) {
    delete decoder;
    return configured;
  }
  *out = decoder;
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
