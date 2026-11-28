// viewer_cpu 套件：主控端的「解码 → CPU 渲染 → RGBA」这条路。
//
// 为什么要单独验：Linux 的渲染路径与 Windows 完全不同（没有共享纹理，只有 CPU 拷贝），
// 而「黑屏/颜色错/尺寸错」在这条路上都不会报错 —— 必须逐像素断言。
// 输入是**编码器真实产出的码流**（不是手工拼的 NAL），所以顺带把
// 「软件编码器 → 软件解码器」这对实现钉在一起。

#include "media_test_support.hpp"
#include "mini_test.hpp"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include "nycdesk/media/color_convert.hpp"
#include "nycdesk/media/decoder.hpp"
#include "nycdesk/media/encoder.hpp"
#include "render_cpu.hpp"

namespace {

using nycdesk::Status;
using nycdesk::linux_media::CpuFrameInfo;
using nycdesk::linux_media::CpuVideoRenderer;
using nycdesk::media::DecodedFrame;
using nycdesk::media::DecoderConfig;
using nycdesk::media::EncoderConfig;
using nycdesk::media::EncodedPacket;
using nycdesk::media::FrameBuffer;
using nycdesk::media::RenderTarget;
using nycdesk::media::VideoDecoder;
using nycdesk::media::VideoEncoder;

constexpr std::uint32_t kWidth = 320;
constexpr std::uint32_t kHeight = 240;

std::vector<std::uint8_t> QuadrantBgra() {
  static constexpr std::uint8_t kColors[2][2][3] = {
      {{0x00, 0x00, 0xFF}, {0x00, 0xFF, 0x00}},
      {{0xFF, 0x00, 0x00}, {0x00, 0xFF, 0xFF}}};
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kWidth) * kHeight * 4u);
  for (std::uint32_t y = 0; y < kHeight; ++y) {
    std::uint8_t* row = pixels.data() + static_cast<std::size_t>(y) * kWidth * 4u;
    const std::uint8_t(*colors)[3] = kColors[(y < kHeight / 2) ? 0 : 1];
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      const std::uint8_t* bgr = colors[(x < kWidth / 2) ? 0 : 1];
      std::uint8_t* pixel = row + static_cast<std::size_t>(x) * 4u;
      pixel[0] = bgr[0];
      pixel[1] = bgr[1];
      pixel[2] = bgr[2];
      pixel[3] = 0xFF;
    }
  }
  return pixels;
}

// 编码一帧四象限图，返回第一个码流包的**拷贝**。
// 必须拷贝：EncodedPacket.data 指向编码器内部缓冲，只在下一次 Encode 之前有效；
// 把编码器留在函数里、把指针带出去，拿到的是已释放内存（实测表现为解码器报
// dsNoParamSets —— 一个完全指向「码流坏了」的假象）。
bool EncodeOnePacket(const std::vector<std::uint8_t>& pixels, std::vector<std::uint8_t>* packet_bytes,
                     bool* keyframe, bool* has_sps_pps) {
  EncoderConfig config;
  config.width = kWidth;
  config.height = kHeight;
  config.fps = 30;
  config.target_bitrate_kbps = 2000;
  config.max_bitrate_kbps = 3000;
  config.keyframe_interval = 60;
  VideoEncoder* raw = nullptr;
  if (!nycdesk::IsOk(nycdesk::media::CreateVideoEncoder(config, &raw)) || raw == nullptr) {
    return false;
  }
  std::unique_ptr<VideoEncoder> encoder(raw);
  for (int attempt = 0; attempt < 6; ++attempt) {
    const std::uint64_t pts = static_cast<std::uint64_t>(attempt) * 33333u;
    if (!nycdesk::IsOk(encoder->Encode(nycdesk::ByteSpan{pixels.data(), pixels.size()}, kWidth * 4u, pts))) {
      return false;
    }
    EncodedPacket packet;
    const Status taken = encoder->TakePacket(&packet);
    if (nycdesk::IsOk(taken)) {
      packet_bytes->assign(packet.data, packet.data + packet.size);
      if (keyframe != nullptr) {
        *keyframe = packet.keyframe;
      }
      if (has_sps_pps != nullptr) {
        *has_sps_pps = packet.has_sps_pps;
      }
      return true;
    }
    if (taken != Status::NotFound) {
      return false;
    }
  }
  return false;
}

struct Rgb {
  int r;
  int g;
  int b;
};

Rgb ReadRgba(const std::vector<std::uint8_t>& rgba, std::uint32_t stride, std::uint32_t x, std::uint32_t y) {
  const std::uint8_t* pixel = rgba.data() + static_cast<std::size_t>(y) * stride + static_cast<std::size_t>(x) * 4u;
  return Rgb{pixel[0], pixel[1], pixel[2]};
}

bool Near(int actual, int expected, int tolerance) { return actual >= expected - tolerance && actual <= expected + tolerance; }

}  // namespace

TEST(viewer_cpu_decodes_and_presents_quadrants) {
  const std::vector<std::uint8_t> pixels = QuadrantBgra();
  std::vector<std::uint8_t> packet;
  bool packet_keyframe = false;
  bool packet_has_sps_pps = false;
  const bool encoded = EncodeOnePacket(pixels, &packet, &packet_keyframe, &packet_has_sps_pps);
  CHECK(encoded);
  if (!encoded) {
    return;
  }
  std::fprintf(stdout, "  packet %zu bytes keyframe=%d sps_pps=%d\n", packet.size(),
               packet_keyframe ? 1 : 0, packet_has_sps_pps ? 1 : 0);
  CHECK(!packet.empty());
  CHECK(packet_has_sps_pps);

  DecoderConfig decoder_config;
  decoder_config.max_width = static_cast<std::uint16_t>(kWidth);
  decoder_config.max_height = static_cast<std::uint16_t>(kHeight);
  VideoDecoder* raw_decoder = nullptr;
  CHECK_EQ(nycdesk::media::CreateVideoDecoder(decoder_config, &raw_decoder), Status::Ok);
  if (raw_decoder == nullptr) {
    return;
  }
  std::unique_ptr<VideoDecoder> decoder(raw_decoder);

  CpuVideoRenderer renderer;
  RenderTarget target;
  CHECK_EQ(renderer.Init(target), Status::Ok);

  // 还没有帧时：CopyLatestFrame 必须 NotFound（不是「返回一张空图」）。
  CpuFrameInfo empty_info;
  CHECK_EQ(renderer.CopyLatestFrame(nullptr, 0, &empty_info), Status::NotFound);

  const Status decoded = decoder->Decode(nycdesk::ByteSpan{packet.data(), packet.size()}, 1234);
  CHECK_EQ(decoded, Status::Ok);
  DecodedFrame frame;
  const Status taken = decoder->TakeFrame(&frame);
  CHECK_EQ(taken, Status::Ok);
  if (!nycdesk::IsOk(taken) || frame.data == nullptr) {
    // 解不出来就不要继续读像素：空 vector 上的越界读会把「一条断言失败」变成一次段错误，
    // 让人以为是产品崩了。
    return;
  }
  std::fprintf(stdout, "  decoded %ux%u stride=%u format=%d keyframe=%d\n", frame.width, frame.height,
               frame.stride, static_cast<int>(frame.format), frame.keyframe ? 1 : 0);
  CHECK_EQ(frame.width, static_cast<std::uint16_t>(kWidth));
  CHECK_EQ(frame.height, static_cast<std::uint16_t>(kHeight));
  CHECK_EQ(static_cast<int>(frame.format), static_cast<int>(nycdesk::PixelFmt::NV12));
  CHECK(frame.keyframe);  // 第一个包必须是 IDR（编码器请求关键帧）

  FrameBuffer buffer;
  buffer.data = const_cast<std::uint8_t*>(frame.data);
  buffer.size = frame.size;
  buffer.width = frame.width;
  buffer.height = frame.height;
  buffer.stride = frame.stride;
  buffer.format = frame.format;
  buffer.timestamp_us = frame.pts_us;
  CHECK_EQ(renderer.Present(buffer), Status::Ok);

  // 先问尺寸（不分配），再按尺寸取像素：这是 FFI 那条路径的真实调用顺序。
  CpuFrameInfo info;
  CHECK_EQ(renderer.CopyLatestFrame(nullptr, 0, &info), Status::Ok);
  CHECK_EQ(info.width, kWidth);
  CHECK_EQ(info.height, kHeight);
  CHECK_EQ(info.stride, kWidth * 4u);
  CHECK_EQ(info.sequence, static_cast<std::uint64_t>(1));

  std::vector<std::uint8_t> rgba(static_cast<std::size_t>(info.stride) * info.height);
  CHECK_EQ(renderer.CopyLatestFrame(rgba.data(), rgba.size(), &info), Status::Ok);

  // 四象限逐块取中心，容差 40：YUV 4:2:0 往返 + BT.601 整数近似会把纯色拉偏十几个单位，
  // 但不会把红变成绿。容差只用来吸收色度子采样的边缘效应，不用来迁就实现错误。
  const Rgb top_left = ReadRgba(rgba, info.stride, kWidth / 4, kHeight / 4);
  const Rgb top_right = ReadRgba(rgba, info.stride, kWidth * 3 / 4, kHeight / 4);
  const Rgb bottom_left = ReadRgba(rgba, info.stride, kWidth / 4, kHeight * 3 / 4);
  const Rgb bottom_right = ReadRgba(rgba, info.stride, kWidth * 3 / 4, kHeight * 3 / 4);
  std::fprintf(stdout, "  TL=(%d,%d,%d) TR=(%d,%d,%d) BL=(%d,%d,%d) BR=(%d,%d,%d)\n", top_left.r,
               top_left.g, top_left.b, top_right.r, top_right.g, top_right.b, bottom_left.r,
               bottom_left.g, bottom_left.b, bottom_right.r, bottom_right.g, bottom_right.b);
  CHECK(Near(top_left.r, 0xFF, 40) && Near(top_left.g, 0x00, 40) && Near(top_left.b, 0x00, 40));
  CHECK(Near(top_right.r, 0x00, 40) && Near(top_right.g, 0xFF, 40) && Near(top_right.b, 0x00, 40));
  CHECK(Near(bottom_left.r, 0x00, 40) && Near(bottom_left.g, 0x00, 40) && Near(bottom_left.b, 0xFF, 40));
  CHECK(Near(bottom_right.r, 0xFF, 40) && Near(bottom_right.g, 0xFF, 40) && Near(bottom_right.b, 0x00, 40));

  // 容量不足必须报 InvalidArgument，且仍然回填真实尺寸（调用方据此扩容）。
  std::vector<std::uint8_t> too_small(16, 0);
  CpuFrameInfo small_info;
  CHECK_EQ(renderer.CopyLatestFrame(too_small.data(), too_small.size(), &small_info), Status::InvalidArgument);
  CHECK_EQ(small_info.width, kWidth);
  CHECK_EQ(renderer.frames_presented(), static_cast<std::uint64_t>(1));

  // Shutdown 之后再取帧必须 NotFound（不是给一张旧图）。
  renderer.Shutdown();
  CHECK_EQ(renderer.CopyLatestFrame(nullptr, 0, &small_info), Status::NotFound);
}

TEST(viewer_cpu_rejects_non_video_format) {
  CpuVideoRenderer renderer;
  CHECK_EQ(renderer.Init(RenderTarget{}), Status::Ok);
  FrameBuffer buffer;
  std::uint8_t pixel[4] = {0, 0, 0, 0};
  buffer.data = pixel;
  buffer.size = sizeof(pixel);
  buffer.width = 1;
  buffer.height = 1;
  buffer.stride = 4;
  buffer.format = nycdesk::PixelFmt::NV12;  // 1x1 的 NV12 没有定义（取偶后为 0）
  CHECK_EQ(renderer.Present(buffer), Status::InvalidArgument);
}
