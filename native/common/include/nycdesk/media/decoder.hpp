// 视频解码器接口（P1 契约 v2-P1）。实现：Windows 走 native/win_media/decoder_mf.cpp（MF），
// Linux 走 native/linux_media/decoder_openh264.cpp（OpenH264）。
//
// 与 VideoEncoder 对称的分层纪律：接口在 common，实现按平台各一份，本文件无 .cpp。
//
// 语义约定（各平台实现必须逐条满足）：
//   * 一个实例**不是线程安全的**：Decode / TakeFrame / Configure 必须由同一线程串行调用。
//   * Decode 是**非阻塞**的：送入一个 Annex-B 包（可能含多 NAL、含 SPS/PPS），
//     参数非法返回 InvalidArgument，解码器内部队列满返回 Busy。
//   * TakeFrame 是**非阻塞**的：暂无输出帧返回 NotFound。
//   * TakeFrame 返回的 DecodedFrame.data 指向**解码器内部缓冲**，只保证在**下一次 Decode 之前**有效；
//     跨帧使用必须自行拷贝。
//   * Flush 用于「文件结束/切流」时排空延迟帧（B 帧/重排序缓冲）：调用后反复 TakeFrame 直到 NotFound；
//     Flush 之后继续 Decode 视为开始新一段码流（实现可选择重新配置）。
//   * Configure 幂等；Configure 前调用 Decode/TakeFrame 返回 Internal。
//   * Shutdown 幂等；Shutdown 后除 Shutdown 外所有方法返回 Internal。
//   * caps() 必须如实反映：不支持的 codec/尺寸返回零值能力（h264=false 等），不得「先报 true 再失败」。
//
// 输出像素格式：P1 目标为 NV12（PixelFmt::NV12）；若平台只能给 BGRA，实现必须在 caps() 与
// DecodedFrame.format 中如实标注，不得让上层按 NV12 解读。

#ifndef NYCDESK_MEDIA_DECODER_HPP_
#define NYCDESK_MEDIA_DECODER_HPP_

#include <cstddef>
#include <cstdint>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace media {

struct DecoderConfig {
  // 期望输出尺寸上限（0 = 不限制，按码流 SPS 决定）。解码器不受此约束硬裁剪，只用来做资源预估。
  std::uint16_t max_width{1920}, max_height{1080};
  protocol::Codec codec{protocol::Codec::H264};
  protocol::Chroma chroma{protocol::Chroma::Yuv420};
  bool prefer_hardware{false};
};

// 解码配置合法性（P1 只交付 H.264 + 4:2:0）。与编码器同一条纪律：判定放 common 的策略层，
// 平台实现直接调用，平台目录里不出现 codec/chroma 判断（boundary 规则 5）。
inline Status ValidateDecoderConfig(const DecoderConfig& config) {
  if (config.max_width == 1 || config.max_height == 1) {
    return Status::InvalidArgument;  // 0 = 不限制；1 是退化尺寸
  }
  const bool supported =
      config.codec == protocol::Codec::H264 && config.chroma == protocol::Chroma::Yuv420;
  return supported ? Status::Ok : Status::NotSupported;
}

// 一帧解码结果（指向解码器内部缓冲，下一次 Decode 前有效）。
struct DecodedFrame {
  const std::uint8_t* data{nullptr};
  std::size_t size{0};
  std::uint32_t stride{0};  // Y 平面行字节数；UV 平面紧随其后，stride 相同
  std::uint16_t width{0}, height{0};
  PixelFmt format{PixelFmt::NV12};
  bool keyframe{false};
  std::uint64_t pts_us{0};
};

class VideoDecoder {
 public:
  virtual ~VideoDecoder() = default;

  virtual Status Configure(const DecoderConfig& config) = 0;
  virtual Status Decode(ByteSpan annexb, std::uint64_t pts_us) = 0;
  virtual Status TakeFrame(DecodedFrame* out) = 0;
  virtual Status Flush() = 0;
  virtual EncoderCaps caps() const = 0;
  virtual void Shutdown() = 0;
};

// 平台实现入口（批次 2 实现）。失败时 *out 保持 nullptr。
Status CreateVideoDecoder(const DecoderConfig& config, VideoDecoder** out);

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_DECODER_HPP_
