// EncoderCaps ↔ session.config 判据单测（F31 的消费侧）。
//
// 为什么这条判据必须独立成测试：它是「本机到底能编什么」这件事**唯一**被消费的地方。
// QueryCaps 报 0/false 是「查不到」，不是「不支持任何东西」——把两者混为一谈的后果
// 是「探测失败就静默降级成 0×0 编码」，或者反过来「没探测就宣称支持 H.265」。
// 所以这里把「未知能力 → 拒绝」「声明 false → 拒绝」「超限 → 拒绝」三档分别钉住。

#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/media/encoder.hpp"

namespace {

using nycdesk::Status;
using nycdesk::media::EncoderCaps;
using nycdesk::media::EncoderKind;
using nycdesk::media::EncoderKindName;
using nycdesk::media::ValidateConfigAgainstCaps;
using nycdesk::protocol::Chroma;
using nycdesk::protocol::Codec;
using nycdesk::protocol::Config;
using nycdesk::protocol::ProfileId;

EncoderCaps MakeCaps(bool h264, bool h265, bool av1, bool hardware, std::uint32_t max_width,
                     std::uint32_t max_height) {
  EncoderCaps caps;
  caps.h264 = h264;
  caps.h265 = h265;
  caps.av1 = av1;
  caps.hardware = hardware;
  caps.max_width = max_width;
  caps.max_height = max_height;
  return caps;
}

Config MakeConfig(Codec codec, Chroma chroma, std::uint16_t max_width, std::uint16_t max_height) {
  Config config;
  config.profile = ProfileId::Office;
  config.codec = codec;
  config.chroma = chroma;
  config.max_width = max_width;
  config.max_height = max_height;
  return config;
}

}  // namespace

TEST(caps_policy_h264_within_limits_ok) {
  const EncoderCaps caps = MakeCaps(true, false, false, false, 1920, 1088);
  CHECK_EQ(ValidateConfigAgainstCaps(caps, MakeConfig(Codec::H264, Chroma::Yuv420, 1920, 1080)),
           Status::Ok);
  // 0 = 调用方没限尺寸：不许因为「没要求」被判成不支持。
  CHECK_EQ(ValidateConfigAgainstCaps(caps, MakeConfig(Codec::H264, Chroma::Yuv420, 0, 0)),
           Status::Ok);
}

TEST(caps_policy_rejects_unsupported_codec_and_chroma) {
  const EncoderCaps caps = MakeCaps(true, false, false, false, 1920, 1088);
  CHECK_EQ(ValidateConfigAgainstCaps(caps, MakeConfig(Codec::H265, Chroma::Yuv420, 1280, 720)),
           Status::NotSupported);
  CHECK_EQ(ValidateConfigAgainstCaps(caps, MakeConfig(Codec::Av1, Chroma::Yuv420, 1280, 720)),
           Status::NotSupported);
  CHECK_EQ(ValidateConfigAgainstCaps(caps, MakeConfig(Codec::Raw, Chroma::Yuv420, 1280, 720)),
           Status::NotSupported);
  // 4:4:4 本交付没有（ValidateEncoderConfig 同一条口径），即使编码器说支持 H.264 也不行。
  CHECK_EQ(ValidateConfigAgainstCaps(caps, MakeConfig(Codec::H264, Chroma::Yuv444, 1280, 720)),
           Status::NotSupported);

  // 平台真的报了 H.265 就得放行——判据读的是 caps，不是写死的产品决定。
  const EncoderCaps hevc = MakeCaps(true, true, false, true, 3840, 2160);
  CHECK_EQ(ValidateConfigAgainstCaps(hevc, MakeConfig(Codec::H265, Chroma::Yuv420, 1920, 1080)),
           Status::Ok);
}

TEST(caps_policy_rejects_oversize_and_unknown_caps) {
  const EncoderCaps caps = MakeCaps(true, false, false, false, 1920, 1088);
  CHECK_EQ(ValidateConfigAgainstCaps(caps, MakeConfig(Codec::H264, Chroma::Yuv420, 1921, 1080)),
           Status::NotSupported);
  CHECK_EQ(ValidateConfigAgainstCaps(caps, MakeConfig(Codec::H264, Chroma::Yuv420, 1920, 1089)),
           Status::NotSupported);
  CHECK_EQ(ValidateConfigAgainstCaps(caps, MakeConfig(Codec::H264, Chroma::Yuv420, 1920, 1088)),
           Status::Ok);

  // 探测失败/未探测：max 为 0 时不许把它当成「无上限」，也不许当成「支持一切」。
  const EncoderCaps unknown = MakeCaps(false, false, false, false, 0, 0);
  CHECK_EQ(ValidateConfigAgainstCaps(unknown, MakeConfig(Codec::H264, Chroma::Yuv420, 640, 480)),
           Status::NotSupported);
  // 报了 h264 = true 却没报到尺寸（半截探测结果）：仍然拒绝，不猜。
  const EncoderCaps half = MakeCaps(true, false, false, false, 0, 0);
  CHECK_EQ(ValidateConfigAgainstCaps(half, MakeConfig(Codec::H264, Chroma::Yuv420, 640, 480)),
           Status::NotSupported);
}

// 编码器品牌名是「运维照着去查组件」的那一份数据：Linux 的软件编码器绝不许报成 mf_*。
// 同时把既有枚举值钉住 —— 加值可以，改既有值会让线上日志/指标对不上历史（NYCD-47）。
TEST(caps_policy_encoder_kind_names_are_platform_true) {
  CHECK(std::string(EncoderKindName(EncoderKind::MfSoftware)) == "mf_software");
  CHECK(std::string(EncoderKindName(EncoderKind::OpenH264)) == "openh264");
  CHECK(std::string(EncoderKindName(EncoderKind::None)) == "none");
  // Linux 侧的名字里不许出现 Windows 的牌子前缀。
  CHECK(std::string(EncoderKindName(EncoderKind::OpenH264)).find("mf_") == std::string::npos);

  static_assert(static_cast<std::uint8_t>(EncoderKind::None) == 0, "None 的既有值不许变");
  static_assert(static_cast<std::uint8_t>(EncoderKind::MfSoftware) == 1, "MfSoftware 的既有值不许变");
  static_assert(static_cast<std::uint8_t>(EncoderKind::Vaapi) == 5, "Vaapi 的既有值不许变");
  static_assert(static_cast<std::uint8_t>(EncoderKind::OpenH264) == 6, "OpenH264 是追加值，排在末尾");
}
