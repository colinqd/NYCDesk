// h264_encoder 套件：Linux 软件编码器的契约、码流合法性与往返画质。
//
// 断言口径（与 Windows 侧 smoke-video-e2e 对齐）：
//   * 关键帧必须真的带 SPS/PPS（has_sps_pps 是扫描出来的，不是猜的）；
//   * 「编出来了」必须用**解码回原图**来证明：四象限逐块 Y 与整帧 PSNR 都要过，
//     因为「N 字节的码流」在完全损坏时也是 N 字节；
//   * 这些用例**不需要 X server**：输入是合成 BGRA，验的是编码器本身。

#include "media_test_support.hpp"
#include "mini_test.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "encoder_openh264.hpp"
#include "nycdesk/media/color_convert.hpp"
#include "nycdesk/media/encoder.hpp"
#include "nycdesk/media/quality.hpp"

namespace {

using nycdesk::Status;
namespace ts = nycdesk::linux_media::test_support;

using nycdesk::linux_media::ProbeOpenH264Caps;
using ts::DecodeAnnexB;
using ts::DecodedFrame;
using nycdesk::media::EncoderConfig;
using nycdesk::media::EncodedPacket;
using nycdesk::media::EncoderCaps;
using nycdesk::media::VideoEncoder;

constexpr std::uint32_t kWidth = 320;
constexpr std::uint32_t kHeight = 240;

EncoderConfig MakeConfig() {
  EncoderConfig config;
  config.width = kWidth;
  config.height = kHeight;
  config.fps = 30;
  config.target_bitrate_kbps = 2000;
  config.max_bitrate_kbps = 3000;
  config.keyframe_interval = 60;
  return config;
}

// 四象限四色（B,G,R 顺序写入 BGRA）：红/绿/蓝/黄。四个 Y 值互不相同且相距很远，
// 所以「行/列翻转」「通道顺序错」「全黑」都能被逐块断言抓出来。
std::vector<std::uint8_t> QuadrantBgra(std::uint32_t width, std::uint32_t height) {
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
bool EncodeUntilPacket(VideoEncoder* encoder, const std::vector<std::uint8_t>& pixels,
                       std::uint64_t pts_base, EncodedPacket* packet) {
  for (int attempt = 0; attempt < 6; ++attempt) {
    const std::uint64_t pts = pts_base + static_cast<std::uint64_t>(attempt) * 33333u;
    const Status encoded =
        encoder->Encode(nycdesk::ByteSpan{pixels.data(), pixels.size()}, kWidth * 4u, pts);
    if (!nycdesk::IsOk(encoded)) {
      return false;
    }
    const Status taken = encoder->TakePacket(packet);
    if (nycdesk::IsOk(taken)) {
      return true;
    }
    if (taken != Status::NotFound) {
      return false;
    }
  }
  return false;
}

}  // namespace

TEST(h264_encoder_caps_are_software_only) {
  const EncoderCaps caps = ProbeOpenH264Caps();
  std::fprintf(stdout, "  caps h264=%d hardware=%d max=%ux%u\n", caps.h264 ? 1 : 0,
               caps.hardware ? 1 : 0, caps.max_width, caps.max_height);
  CHECK(caps.h264);
  CHECK(!caps.hardware);  // OpenH264 是纯软件：报硬编就是假能力
  CHECK(caps.max_width >= 1280);  // 实测阶梯的下界：连 720p 都起不来会被报成 h264=false
  CHECK(caps.max_height >= 720);
}

TEST(h264_encoder_first_packet_is_idr_with_parameter_sets) {
  VideoEncoder* encoder = nullptr;
  CHECK_EQ(nycdesk::media::CreateVideoEncoder(MakeConfig(), &encoder), Status::Ok);
  if (encoder == nullptr) {
    return;
  }
  // Configure 之前调用是调用方用错：必须是 Internal，而不是静默出帧。
  EncodedPacket early;
  CHECK_EQ(encoder->TakePacket(&early), Status::NotFound);

  const std::vector<std::uint8_t> pixels = QuadrantBgra(kWidth, kHeight);
  CHECK_EQ(encoder->Encode(nycdesk::ByteSpan{pixels.data(), pixels.size()}, kWidth * 4u, 12345),
           Status::Ok);

  EncodedPacket packet;
  CHECK_EQ(encoder->TakePacket(&packet), Status::Ok);
  std::printf("  packet size=%zu nals=%u keyframe=%d sps_pps=%d pts=%llu frame_id=%u\n", packet.size,
              static_cast<unsigned>(packet.nals), packet.keyframe ? 1 : 0,
              packet.has_sps_pps ? 1 : 0, static_cast<unsigned long long>(packet.pts_us),
              packet.frame_id);
  CHECK(packet.size > 0);
  CHECK(packet.nals >= 3);  // SPS + PPS + IDR 至少三条 NAL
  CHECK(packet.keyframe);
  CHECK(packet.has_sps_pps);  // 关键帧自带参数集：中途加入的主控端才能解
  CHECK_EQ(packet.pts_us, static_cast<std::uint64_t>(12345));
  CHECK_EQ(packet.frame_id, 0u);

  encoder->Shutdown();
  delete encoder;
}

TEST(h264_encoder_roundtrip_quadrant_colors) {
  VideoEncoder* encoder = nullptr;
  CHECK_EQ(nycdesk::media::CreateVideoEncoder(MakeConfig(), &encoder), Status::Ok);
  if (encoder == nullptr) {
    return;
  }
  const std::vector<std::uint8_t> pixels = QuadrantBgra(kWidth, kHeight);
  EncodedPacket packet;
  CHECK(EncodeUntilPacket(encoder, pixels, 0, &packet));
  // 码流只保活到下一次 Encode：先拷出来再解，别指望 packet.data 一直在。
  std::vector<std::uint8_t> bitstream(packet.data, packet.data + packet.size);

  const std::vector<std::uint8_t> reference =
      ts::ReferenceY(pixels, kWidth * 4u, kWidth, kHeight);
  CHECK_EQ(reference.size(), static_cast<std::size_t>(kWidth) * kHeight);

  // 解回去：尺寸、四象限中心点、整帧 PSNR 都在这个函数里判（门槛与 Windows 侧同口径 35 dB）。
  const ts::RoundTrip trip =
      ts::RoundTripCheck(bitstream.data(), bitstream.size(),
                                                        reference, kWidth, kWidth, kHeight, 8);
  CHECK(trip.decoded);
  CHECK(trip.Matches(kWidth, kHeight));
  CHECK(trip.quadrants_ok);
  CHECK(trip.psnr_db >= 35.0);

  encoder->Shutdown();
  delete encoder;
}

TEST(h264_encoder_keyframe_request_is_honoured) {
  VideoEncoder* encoder = nullptr;
  CHECK_EQ(nycdesk::media::CreateVideoEncoder(MakeConfig(), &encoder), Status::Ok);
  if (encoder == nullptr) {
    return;
  }
  const std::vector<std::uint8_t> pixels = QuadrantBgra(kWidth, kHeight);
  EncodedPacket packet;
  CHECK(EncodeUntilPacket(encoder, pixels, 0, &packet));
  CHECK(packet.keyframe);  // 首帧必 IDR

  CHECK(EncodeUntilPacket(encoder, pixels, 33333 * 2, &packet));
  std::printf("  second packet keyframe=%d sps_pps=%d\n", packet.keyframe ? 1 : 0,
              packet.has_sps_pps ? 1 : 0);
  CHECK(!packet.keyframe);  // 同画面第二帧不该是关键帧（否则 GOP 形同虚设）

  CHECK_EQ(encoder->RequestKeyframe(), Status::Ok);
  CHECK(EncodeUntilPacket(encoder, pixels, 33333 * 8, &packet));
  std::printf("  forced packet keyframe=%d sps_pps=%d\n", packet.keyframe ? 1 : 0,
              packet.has_sps_pps ? 1 : 0);
  CHECK(packet.keyframe);  // 请求了就必须给：假 Ok 会让花屏永不恢复
  CHECK(packet.has_sps_pps);

  encoder->Shutdown();
  delete encoder;
}

TEST(h264_encoder_rejects_bad_input_and_after_shutdown) {
  EncoderConfig unsupported = MakeConfig();
  unsupported.codec = nycdesk::protocol::Codec::H265;
  VideoEncoder* rejected = nullptr;
  CHECK_EQ(nycdesk::media::CreateVideoEncoder(unsupported, &rejected), Status::NotSupported);
  CHECK(rejected == nullptr);  // 失败时不许交出一个半死的实例

  VideoEncoder* encoder = nullptr;
  CHECK_EQ(nycdesk::media::CreateVideoEncoder(MakeConfig(), &encoder), Status::Ok);
  if (encoder == nullptr) {
    return;
  }
  const std::vector<std::uint8_t> pixels = QuadrantBgra(kWidth, kHeight);
  // stride 装不下一行：必须拒绝，不能越界读调用方缓冲。
  CHECK_EQ(encoder->Encode(nycdesk::ByteSpan{pixels.data(), pixels.size()}, kWidth * 4u - 8u, 0),
           Status::InvalidArgument);
  // 缓冲比「stride × 高度」小：同样拒绝。
  CHECK_EQ(encoder->Encode(nycdesk::ByteSpan{pixels.data(), 1000}, kWidth * 4u, 0),
           Status::InvalidArgument);
  CHECK_EQ(encoder->TakePacket(nullptr), Status::InvalidArgument);

  encoder->Shutdown();
  encoder->Shutdown();  // 幂等
  CHECK_EQ(encoder->Encode(nycdesk::ByteSpan{pixels.data(), pixels.size()}, kWidth * 4u, 0),
           Status::Internal);
  delete encoder;
}

// 验收（NYCD-47 #2）：Linux 的软件编码器必须**自己报** EncoderKind::OpenH264。
// 为什么这条必须在编码器上断言而不是在日志字符串上：会话层的 encoder= 是从 kind 拼出来的，
// 只要 kind 报对了，日志就不可能再出现 mf_*；反过来若只钉字符串，换实现时没人会发现名字没跟上。
TEST(h264_encoder_reports_openh264_kind) {
  VideoEncoder* raw = nullptr;
  CHECK_EQ(nycdesk::media::CreateVideoEncoder(MakeConfig(), &raw), Status::Ok);
  if (raw == nullptr) {
    return;
  }
  const std::unique_ptr<VideoEncoder> encoder(raw);
  CHECK_EQ(encoder->kind(), nycdesk::media::EncoderKind::OpenH264);
  const char* name = nycdesk::media::EncoderKindName(encoder->kind());
  std::printf("  encoder kind=%d name=%s\n", static_cast<int>(encoder->kind()), name);
  CHECK(std::string(name) == "openh264");
  // Linux 上不许出现 Windows 的牌子（NYCD-47：host_state 曾硬写 encoder=mf_software）。
  CHECK(std::string(name).find("mf_") == std::string::npos);
}
