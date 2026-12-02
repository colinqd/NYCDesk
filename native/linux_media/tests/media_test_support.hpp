// linux_media 用例的共享夹具：H.264 解码（OpenH264 的**解码**端）、参考 Y 平面、
// 四象限比对、DRM 渲染节点探测。
//
// 为什么集中在一个头里而不是各用例各写一份：两份「同一件事」的夹具一定会漂移，而漂移后
// 的表现是「A 套件绿、B 套件红」被误读成产品问题（NYCD-18 的教训：夹具与实现错在同一个假设上，
// 单测会永远绿）。
//
// 为什么解码器在测试里而不是在产品里：Linux 侧的被控端职责是「抓 + 编 + 发」，
// 解码属于主控端（W4 的另一条路径）。而「编出来的码流能不能解回原图」是编码器唯一
// 诚实的验收方式 —— 只断言「编出了 N 字节」在码流完全损坏时也会绿（NYCD-18 的教训：
// 注入计数正常不等于按键到位）。
//
// 用同一个库的解码端而不是另引 FFmpeg：Windows 侧的验收口径也是「MF 编 → MF 解」，
// 编解两侧独立实现即足以证明码流合法（格式错、参数集缺失、切片语法错都会解不出来）。

#ifndef NYCDESK_LINUX_MEDIA_TESTS_MEDIA_TEST_SUPPORT_HPP_
#define NYCDESK_LINUX_MEDIA_TESTS_MEDIA_TEST_SUPPORT_HPP_

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include <unistd.h>

#include <wels/codec_api.h>

#include "mini_test.hpp"

#include "nycdesk/media/color_convert.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/quality.hpp"

namespace nycdesk {
namespace linux_media {
namespace test_support {

struct DecodedFrame {
  std::vector<std::uint8_t> i420;  // Y 平面在前，其后 U、V（各自的 stride 都记在下面）
  int width{0};
  int height{0};
  int y_stride{0};
  int u_stride{0};
  int v_stride{0};

  const std::uint8_t* y() const noexcept { return i420.empty() ? nullptr : i420.data(); }
  const std::uint8_t* u() const noexcept {
    return i420.empty() ? nullptr : i420.data() + static_cast<std::size_t>(y_stride) * height;
  }
  const std::uint8_t* v() const noexcept {
    return i420.empty() ? nullptr
                        : i420.data() + static_cast<std::size_t>(y_stride) * height +
                              static_cast<std::size_t>(u_stride) * (height / 2);
  }
};

// 解一段 Annex-B。失败（解码器报错或没有出图）返回 false 并把原因打到 stdout，
// 让用例的 -V 日志里能看见「解不出来」而不是只有一条 FAIL。
inline bool DecodeAnnexB(const std::uint8_t* data, std::size_t size, DecodedFrame* out) {
  if (data == nullptr || size == 0 || out == nullptr) {
    return false;
  }
  *out = DecodedFrame{};

  ISVCDecoder* decoder = nullptr;
  if (WelsCreateDecoder(&decoder) != 0 || decoder == nullptr) {
    std::fprintf(stdout, "  decoder create failed\n");
    return false;
  }
  SDecodingParam params;
  std::memset(&params, 0, sizeof(params));
  params.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
  bool ok = false;
  if (decoder->Initialize(&params) != 0) {
    std::fprintf(stdout, "  decoder initialize failed\n");
  } else {
    std::uint8_t* planes[3] = {nullptr, nullptr, nullptr};
    SBufferInfo info;
    std::memset(&info, 0, sizeof(info));
    const int rc = decoder->DecodeFrameNoDelay(data, static_cast<int>(size), planes, &info);
    if (rc != 0) {
      std::fprintf(stdout, "  decode rc=%d\n", rc);
    } else if (info.iBufferStatus != 1 || planes[0] == nullptr) {
      std::fprintf(stdout, "  decode produced no picture (status=%d)\n",
                   static_cast<int>(info.iBufferStatus));
    } else {
      const SSysMEMBuffer& buffer = info.UsrData.sSystemBuffer;
      out->width = buffer.iWidth;
      out->height = buffer.iHeight;
      out->y_stride = buffer.iStride[0];
      out->u_stride = buffer.iStride[1];
      out->v_stride = buffer.iStride[1];
      const std::size_t luma = static_cast<std::size_t>(out->y_stride) * out->height;
      const std::size_t chroma = static_cast<std::size_t>(out->u_stride) * (out->height / 2);
      out->i420.assign(luma + chroma * 2u, 0);
      std::uint8_t* dst_y = out->i420.data();
      std::uint8_t* dst_u = dst_y + luma;
      std::uint8_t* dst_v = dst_u + chroma;
      for (int row = 0; row < out->height; ++row) {
        std::memcpy(dst_y + static_cast<std::size_t>(row) * out->y_stride,
                    planes[0] + static_cast<std::size_t>(row) * out->y_stride,
                    static_cast<std::size_t>(out->width));
      }
      for (int row = 0; row < out->height / 2; ++row) {
        std::memcpy(dst_u + static_cast<std::size_t>(row) * out->u_stride,
                    planes[1] + static_cast<std::size_t>(row) * out->u_stride,
                    static_cast<std::size_t>(out->width / 2));
        std::memcpy(dst_v + static_cast<std::size_t>(row) * out->v_stride,
                    planes[2] + static_cast<std::size_t>(row) * out->v_stride,
                    static_cast<std::size_t>(out->width / 2));
      }
      ok = true;
    }
  }
  decoder->Uninitialize();
  WelsDestroyDecoder(decoder);
  return ok;
}

// 参考图：把 BGRA 帧用 common 的转换器算成 Y 平面（BT.601 limited，与编码器同一口径）。
// 两个套件（编码器契约、引擎端到端）都用它，避免各自复制一份色彩口径 ——
// 复制出来的第二份一定会漂移，而漂移后「PSNR 偏低」会被误读成编码器退化。
inline std::vector<std::uint8_t> ReferenceY(const std::vector<std::uint8_t>& bgra,
                                           std::uint32_t stride, std::uint32_t width,
                                           std::uint32_t height) {
  nycdesk::media::Nv12Layout layout;
  if (!nycdesk::media::ComputeNv12Layout(width, height, &layout)) {
    return {};
  }
  std::vector<std::uint8_t> nv12(layout.size, 0);
  if (!nycdesk::IsOk(nycdesk::media::BgraToNv12(nycdesk::ByteSpan{bgra.data(), bgra.size()}, stride,
                                                width, height, nv12.data(), nv12.size()))) {
    return {};
  }
  nv12.resize(static_cast<std::size_t>(layout.width) * layout.height);
  return nv12;
}

// 四象限中心点：翻转/错位会让四个点同时错，而全图平均可能看起来还行。
struct QuadPoint {
  const char* name;
  unsigned x;
  unsigned y;
};

inline std::array<QuadPoint, 4> QuadPoints(std::uint32_t width, std::uint32_t height) {
  return {{{"TL", width / 4, height / 4},
           {"TR", width * 3 / 4, height / 4},
           {"BL", width / 4, height * 3 / 4},
           {"BR", width * 3 / 4, height * 3 / 4}}};
}

// 逐象限比对解码 Y 与参考 Y。用例只负责断言返回值：把「怎么比」放在一处，
// 两边（编码器契约、引擎端到端）就不会一个用 8 级容差、另一个用 12 级而没人知道为什么。
// 返回 false 表示至少有一个点超出容差（明细已打到 stdout，-V 日志里能看到具体差值）。
inline bool QuadrantYWithin(const DecodedFrame& decoded, const std::vector<std::uint8_t>& reference,
                            std::uint32_t ref_stride, std::uint32_t width, std::uint32_t height,
                            int tolerance) {
  bool ok = true;
  for (const QuadPoint& point : QuadPoints(width, height)) {
    const std::uint8_t expected =
        reference[static_cast<std::size_t>(point.y) * ref_stride + point.x];
    const std::uint8_t actual =
        decoded.y()[static_cast<std::size_t>(point.y) * decoded.y_stride + point.x];
    const int diff = static_cast<int>(actual) - static_cast<int>(expected);
    std::printf("  %s expected_y=%u decoded_y=%u diff=%d\n", point.name, expected, actual, diff);
    if (diff > tolerance || diff < -tolerance) {
      ok = false;
    }
  }
  return ok;
}

// 编码器参数：两个套件（编码器契约、主控端 CPU 渲染）必须用同一份 —— 参数不同会让
// 「A 套件绿、B 套件红」被误读成产品问题，而不是夹具差异。
inline nycdesk::media::EncoderConfig MakeEncoderConfig(std::uint32_t width, std::uint32_t height) {
  nycdesk::media::EncoderConfig config;
  config.width = width;
  config.height = height;
  config.fps = 30;
  config.target_bitrate_kbps = 2000;
  config.max_bitrate_kbps = 3000;
  config.keyframe_interval = 60;
  return config;
}

// 四象限四色（B,G,R 顺序写入 BGRA）：红/绿/蓝/黄。四个 Y 值互不相同且相距很远，
// 所以「行/列翻转」「通道顺序错」「全黑」都能被逐块断言抓出来。
inline std::vector<std::uint8_t> QuadrantBgra(std::uint32_t width, std::uint32_t height) {
  // 上排：红/绿；下排：蓝/黄（B,G,R 顺序）。
  static constexpr std::uint8_t kColors[2][2][3] = {
      {{0x00, 0x00, 0xFF}, {0x00, 0xFF, 0x00}},
      {{0xFF, 0x00, 0x00}, {0x00, 0xFF, 0xFF}}};
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4u);
  for (std::uint32_t y = 0; y < height; ++y) {
    std::uint8_t* row = pixels.data() + static_cast<std::size_t>(y) * width * 4u;
    const std::uint8_t(*colors)[3] = kColors[(y < height / 2) ? 0 : 1];
    for (std::uint32_t x = 0; x < width; ++x) {
      const std::uint8_t* bgr = colors[(x < width / 2) ? 0 : 1];
      std::uint8_t* pixel = row + static_cast<std::size_t>(x) * 4u;
      pixel[0] = bgr[0];
      pixel[1] = bgr[1];
      pixel[2] = bgr[2];
      pixel[3] = 0xFF;
    }
  }
  return pixels;
}

// 喂最多 6 帧直到编码器出包。为什么不能假设「一喂一包」：openh264 在 VBV 压力下会跳帧
// （Encode 返回 Ok 但 eFrameType == videoFrameTypeSkip），这是它的码控手段，见实现文件头。
inline bool EncodeFirstPacket(nycdesk::media::VideoEncoder* encoder,
                              const std::vector<std::uint8_t>& pixels, std::uint32_t width,
                              std::uint64_t pts_base, nycdesk::media::EncodedPacket* packet) {
  for (int attempt = 0; attempt < 6; ++attempt) {
    const std::uint64_t pts = pts_base + static_cast<std::uint64_t>(attempt) * 33333u;
    const nycdesk::Status encoded =
        encoder->Encode(nycdesk::ByteSpan{pixels.data(), pixels.size()}, width * 4u, pts);
    if (!nycdesk::IsOk(encoded)) {
      return false;
    }
    const nycdesk::Status taken = encoder->TakePacket(packet);
    if (nycdesk::IsOk(taken)) {
      return true;
    }
    if (taken != nycdesk::Status::NotFound) {
      return false;
    }
  }
  return false;
}

// 单像素读取：BGRA8 与 RGBA8 的字节序不同，读错的症状是「红蓝互换」——
// 而它不会被「不是全黑」这类断言抓到，所以两个套件都走这里，口径只写一次。
struct Rgb {
  int r;
  int g;
  int b;
};

inline Rgb ReadBgrPixel(const std::uint8_t* data, std::uint32_t stride, unsigned x, unsigned y) {
  const std::uint8_t* pixel =
      data + static_cast<std::size_t>(y) * stride + static_cast<std::size_t>(x) * 4u;
  return Rgb{pixel[2], pixel[1], pixel[0]};
}

inline Rgb ReadRgbPixel(const std::uint8_t* data, std::uint32_t stride, unsigned x, unsigned y) {
  const std::uint8_t* pixel =
      data + static_cast<std::size_t>(y) * stride + static_cast<std::size_t>(x) * 4u;
  return Rgb{pixel[0], pixel[1], pixel[2]};
}

// 四象限读数按固定格式打印：两份日志能逐字对照，比各自一行更省事。
inline void PrintQuadCorners(const Rgb& top_left, const Rgb& top_right, const Rgb& bottom_left,
                             const Rgb& bottom_right) {
  std::printf("  TL=(%d,%d,%d) TR=(%d,%d,%d) BL=(%d,%d,%d) BR=(%d,%d,%d)\n", top_left.r,
              top_left.g, top_left.b, top_right.r, top_right.g, top_right.b, bottom_left.r,
              bottom_left.g, bottom_left.b, bottom_right.r, bottom_right.g, bottom_right.b);
}

// 本机有没有 DRM 渲染节点。VA-API 探针的断言必须按这个事实分档，而不是按机器写死结论。
inline bool HasRenderNode() {
  for (int index = 128; index < 192; ++index) {
    char path[32] = {0};
    std::snprintf(path, sizeof(path), "/dev/dri/renderD%d", index);
    if (::access(path, R_OK | W_OK) == 0) {
      return true;
    }
  }
  return false;
}

// 有没有节点**文件**（不要求当前用户能打开）。与 [HasRenderNode] 差的那一档正是
// 「节点在、但当前用户打不开」（WSL2 默认就是这样：renderD128 属 root:render，用户不在组里）。
// 探测的原因字符串必须把这一档和「根本没有节点」分开报，所以断言也要能分开判。
inline bool AnyRenderNodeExists() {
  for (int index = 128; index < 192; ++index) {
    char path[32] = {0};
    std::snprintf(path, sizeof(path), "/dev/dri/renderD%d", index);
    if (::access(path, F_OK) == 0) {
      return true;
    }
  }
  return false;
}

// 「解回去对不对」这件事的完整判定：解码 → 尺寸 → 逐象限 → 整帧 PSNR。
// 两个套件（编码器契约、引擎端到端）都走这一个函数：口径只写一次，谁也不会把
// PSNR 门槛从 35 悄悄改成 30 却没人发现。
struct RoundTrip {
  bool decoded{false};
  int width{0};
  int height{0};
  bool quadrants_ok{false};
  double psnr_db{0.0};

  // 尺寸是否等于送进去的那一帧（解码器可能悄悄按 16 对齐回填，必须断言）。
  bool Matches(std::uint32_t width, std::uint32_t height) const {
    return decoded && this->width == static_cast<int>(width) && this->height == static_cast<int>(height);
  }
};

inline RoundTrip RoundTripCheck(const std::uint8_t* bitstream, std::size_t size,
                                const std::vector<std::uint8_t>& reference,
                                std::uint32_t ref_stride, std::uint32_t width,
                                std::uint32_t height, int tolerance) {
  RoundTrip trip;
  DecodedFrame frame;
  trip.decoded = DecodeAnnexB(bitstream, size, &frame);
  if (!trip.decoded) {
    return trip;
  }
  trip.width = frame.width;
  trip.height = frame.height;
  std::printf("  decoded %dx%d\n", frame.width, frame.height);
  if (frame.width != static_cast<int>(width) || frame.height != static_cast<int>(height)) {
    return trip;  // 尺寸就不对：后面的逐点比对没有意义
  }
  trip.quadrants_ok = QuadrantYWithin(frame, reference, ref_stride, width, height, tolerance);
  nycdesk::media::YPlaneQuality quality;
  nycdesk::media::AccumulateYPlane(frame.y(), static_cast<std::uint32_t>(frame.y_stride),
                                   reference.data(), ref_stride, width, height, &quality);
  trip.psnr_db = nycdesk::media::PsnrY(quality);
  std::printf("  psnr_y_db=%.3f\n", trip.psnr_db);
  return trip;
}

// 「解回去必须过」的断言：尺寸、四象限、整帧 PSNR 三条一次判完。
// 为什么要有这一层：两个套件（编码器契约、引擎端到端）各自抄一遍四条 CHECK 时，
// PSNR 门槛就会在某一次改动里从 35 悄悄变成 30，而没人看得出。
inline void RequireRoundTrip(const std::uint8_t* bitstream, std::size_t size,
                             const std::vector<std::uint8_t>& reference, std::uint32_t ref_stride,
                             std::uint32_t width, std::uint32_t height, int tolerance) {
  const RoundTrip trip = RoundTripCheck(bitstream, size, reference, ref_stride, width, height, tolerance);
  CHECK(trip.decoded);
  CHECK(trip.Matches(width, height));
  CHECK(trip.quadrants_ok);
  CHECK(trip.psnr_db >= 35.0);
}

// 「参考 Y + 尺寸 + 解回去」三件事一次做完。
// 两个套件（编码器契约、引擎端到端）都按这个顺序验；各写一遍的后果是参考图的 stride
// 参数迟早在一处写错 —— 而写错的表现只是 PSNR 偏低，看不出是哪一步错的。
inline void RequireRoundTripOfPixels(const std::uint8_t* bitstream, std::size_t size,
                                     const std::vector<std::uint8_t>& pixels,
                                     std::uint32_t pixel_stride, std::uint32_t width,
                                     std::uint32_t height, int tolerance) {
  const std::vector<std::uint8_t> reference = ReferenceY(pixels, pixel_stride, width, height);
  CHECK_EQ(reference.size(), static_cast<std::size_t>(width) * height);
  RequireRoundTrip(bitstream, size, reference, width, width, height, tolerance);
}

}  // namespace test_support
}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_TESTS_MEDIA_TEST_SUPPORT_HPP_
