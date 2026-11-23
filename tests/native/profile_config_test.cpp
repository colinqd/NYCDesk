// B4 profile 参数解析单测：office/cad 两组参数必须与生成物 `profiles_gen.hpp` 逐字段一致。
//
// 关键点：这里断言的是「与 kProfileOffice / kProfileCad 相等」，而不是「等于 8000」。
// 如果哪天有人把 8000 改成 10000 却只改了 TOML，这个用例会因为读生成物而自动跟上；
// 如果有人手写了一组数字，就会立刻红。

#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/common/profile_config.hpp"
#include "nycdesk/profiles_gen.hpp"

namespace {

using nycdesk::ProfileConfig;
using nycdesk::Status;
using nycdesk::protocol::ProfileId;
using nycdesk::protocol::ProfileParams;

}  // namespace

TEST(profile_config_office_matches_generated_table) {
  ProfileConfig config;
  CHECK_EQ(nycdesk::LoadProfile(ProfileId::Office, &config), Status::Ok);

  const ProfileParams& params = nycdesk::protocol::kProfileOffice;
  CHECK_EQ(config.max_width, params.max_width);
  CHECK_EQ(config.max_height, params.max_height);
  CHECK_EQ(config.fps, params.fps);
  CHECK_EQ(config.bitrate_kbps, params.bitrate_kbps);
  CHECK_EQ(config.chroma, params.chroma);
  CHECK_EQ(config.input_mode, params.input_mode);
  CHECK_EQ(config.keyframe_interval, params.keyframe_interval);
  CHECK_EQ(config.use_udp, params.use_udp);
  CHECK_EQ(config.request_keyframe_on_gap, params.req_keyframe_on_gap);
  CHECK_EQ(config.capture_backend, std::string(params.capture_default));
  CHECK_EQ(config.id, ProfileId::Office);
  CHECK_EQ(std::string(config.name), std::string("office"));
}

TEST(profile_config_cad_matches_generated_table) {
  ProfileConfig config;
  CHECK_EQ(nycdesk::LoadProfile(ProfileId::Cad, &config), Status::Ok);

  const ProfileParams& params = nycdesk::protocol::kProfileCad;
  CHECK_EQ(config.max_width, params.max_width);
  CHECK_EQ(config.max_height, params.max_height);
  CHECK_EQ(config.bitrate_kbps, params.bitrate_kbps);
  CHECK_EQ(config.chroma, params.chroma);
  CHECK_EQ(config.input_mode, params.input_mode);
  CHECK_EQ(config.keyframe_interval, params.keyframe_interval);
  CHECK_EQ(std::string(config.name), std::string("cad"));
}

TEST(profile_config_codec_preference_is_translated) {
  // profiles.toml 里 codec_pref 是字符串（"h264"/"h265"），必须转成协议枚举，且大小写不敏感。
  ProfileConfig office;
  CHECK_EQ(nycdesk::LoadProfile(ProfileId::Office, &office), Status::Ok);
  CHECK_EQ(office.codec, nycdesk::protocol::Codec::H264);
  CHECK_EQ(office.fallback_codec, nycdesk::protocol::Codec::H265);

  ProfileConfig cad;
  CHECK_EQ(nycdesk::LoadProfile(ProfileId::Cad, &cad), Status::Ok);
  CHECK_EQ(cad.codec, nycdesk::protocol::Codec::H265);
  CHECK_EQ(cad.fallback_codec, nycdesk::protocol::Codec::H264);
}

TEST(profile_config_cad_is_sharper_and_faster_than_office) {
  ProfileConfig office;
  ProfileConfig cad;
  CHECK_EQ(nycdesk::LoadProfile(ProfileId::Office, &office), Status::Ok);
  CHECK_EQ(nycdesk::LoadProfile(ProfileId::Cad, &cad), Status::Ok);

  // CAD 要 4:4:4 + 更高码率 + 更短关键帧间隔 + 相对鼠标（这些是产品差异，不是随手写的数字）
  CHECK_EQ(cad.chroma, nycdesk::protocol::Chroma::Yuv444);
  CHECK_EQ(office.chroma, nycdesk::protocol::Chroma::Yuv420);
  CHECK(cad.bitrate_kbps > office.bitrate_kbps);
  CHECK(cad.keyframe_interval < office.keyframe_interval);
  CHECK_EQ(cad.input_mode, nycdesk::protocol::InputMode::Relative);
  CHECK_EQ(office.input_mode, nycdesk::protocol::InputMode::Absolute);
}

TEST(profile_config_null_out_is_invalid) {
  CHECK_EQ(nycdesk::LoadProfile(ProfileId::Office, nullptr), Status::InvalidArgument);
}

TEST(profile_config_validation_accepts_generated_profiles) {
  for (ProfileId id : {ProfileId::Office, ProfileId::Cad}) {
    ProfileConfig config;
    CHECK_EQ(nycdesk::LoadProfile(id, &config), Status::Ok);
    std::string reason;
    CHECK(nycdesk::IsProfileConfigValid(config, &reason));
    CHECK(reason.empty());
  }
}

TEST(profile_config_validation_rejects_broken_values) {
  ProfileConfig config;
  CHECK_EQ(nycdesk::LoadProfile(ProfileId::Office, &config), Status::Ok);

  std::string reason;

  ProfileConfig odd = config;
  odd.max_width = 1921;
  CHECK(!nycdesk::IsProfileConfigValid(odd, &reason));
  CHECK(!reason.empty());

  ProfileConfig zero_size = config;
  zero_size.max_height = 0;
  CHECK(!nycdesk::IsProfileConfigValid(zero_size, &reason));

  ProfileConfig zero_fps = config;
  zero_fps.fps = 0;
  CHECK(!nycdesk::IsProfileConfigValid(zero_fps, &reason));

  ProfileConfig zero_bitrate = config;
  zero_bitrate.bitrate_kbps = 0;
  CHECK(!nycdesk::IsProfileConfigValid(zero_bitrate, &reason));

  ProfileConfig zero_keyframe = config;
  zero_keyframe.keyframe_interval = 0;
  CHECK(!nycdesk::IsProfileConfigValid(zero_keyframe, &reason));

  ProfileConfig empty_backend = config;
  empty_backend.capture_backend.clear();
  CHECK(!nycdesk::IsProfileConfigValid(empty_backend, &reason));

  ProfileConfig bad_codec = config;
  bad_codec.codec = static_cast<nycdesk::protocol::Codec>(99);
  CHECK(!nycdesk::IsProfileConfigValid(bad_codec, &reason));

  // reason 可以省略（不传也不崩）
  ProfileConfig no_reason = config;
  no_reason.max_width = 0;
  CHECK(!nycdesk::IsProfileConfigValid(no_reason));
}

TEST(profile_config_names_are_wire_compatible) {
  CHECK_EQ(std::string(nycdesk::ProfileName(ProfileId::Office)), std::string("office"));
  CHECK_EQ(std::string(nycdesk::ProfileName(ProfileId::Cad)), std::string("cad"));
}
