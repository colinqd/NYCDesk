// profile 参数解析实现。所有数值来自 profiles_gen.hpp（生成物），此处零硬编码参数。

#include "nycdesk/common/profile_config.hpp"

#include <cctype>

namespace nycdesk {
namespace {

char ToLowerAscii(char value) noexcept {
  return static_cast<char>(std::tolower(static_cast<unsigned char>(value)));
}

bool EqualsIgnoreCase(std::string_view left, std::string_view right) noexcept {
  if (left.size() != right.size()) {
    return false;
  }
  for (std::size_t index = 0; index < left.size(); ++index) {
    if (ToLowerAscii(left[index]) != ToLowerAscii(right[index])) {
      return false;
    }
  }
  return true;
}

// "h264" → protocol::Codec::H264。用 CodecName() 做对照，避免再手写一张字符串表。
Status CodecFromPref(std::string_view pref, protocol::Codec* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  for (int index = 0; index <= static_cast<int>(protocol::Codec::Raw); ++index) {
    const protocol::Codec candidate = static_cast<protocol::Codec>(index);
    if (EqualsIgnoreCase(pref, protocol::CodecName(candidate))) {
      *out = candidate;
      return Status::Ok;
    }
  }
  return Status::NotSupported;
}

// C++ 侧的枚举没有 Go 那种 Valid() 方法（生成物只提供 XName/ParseX），
// 因此用 XName() 的兜底值 "unknown" 判「是不是协议定义过的取值」——不另写一份取值表。
bool IsKnownCodec(protocol::Codec value) noexcept {
  return protocol::CodecName(value) != std::string_view("unknown");
}

bool IsKnownChroma(protocol::Chroma value) noexcept {
  return protocol::ChromaName(value) != std::string_view("unknown");
}

bool IsKnownInputMode(protocol::InputMode value) noexcept {
  return protocol::InputModeName(value) != std::string_view("unknown");
}

}  // namespace

std::string_view ProfileName(protocol::ProfileId id) noexcept {
  return id == protocol::ProfileId::Cad ? std::string_view("cad") : std::string_view("office");
}

Status LoadProfile(protocol::ProfileId id, ProfileConfig* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }

  const protocol::ProfileParams& params = protocol::ProfileParamsFor(id);

  ProfileConfig config;
  config.id = id;
  config.name = ProfileName(id);
  config.max_width = params.max_width;
  config.max_height = params.max_height;
  config.fps = params.fps;
  config.bitrate_kbps = params.bitrate_kbps;
  config.chroma = params.chroma;
  config.input_mode = params.input_mode;
  config.capture_backend = std::string(params.capture_default);
  config.use_udp = params.use_udp;
  config.keyframe_interval = params.keyframe_interval;
  config.request_keyframe_on_gap = params.req_keyframe_on_gap;

  // 编码器优先级：第一个是主选，第二个（若有）是回退。
  if (params.codec_pref == nullptr || params.codec_pref_count == 0) {
    return Status::Internal;  // 生成物缺 codec_pref 说明参数表本身坏了
  }
  if (!IsOk(CodecFromPref(params.codec_pref[0], &config.codec))) {
    return Status::NotSupported;
  }
  config.fallback_codec = config.codec;
  if (params.codec_pref_count > 1) {
    protocol::Codec fallback = config.codec;
    if (IsOk(CodecFromPref(params.codec_pref[1], &fallback))) {
      config.fallback_codec = fallback;
    }
  }

  *out = config;
  return Status::Ok;
}

bool IsProfileConfigValid(const ProfileConfig& config, std::string* reason) {
  auto reject = [reason](const char* why) {
    if (reason != nullptr) {
      *reason = why;
    }
    return false;
  };

  if (config.max_width == 0 || config.max_height == 0) {
    return reject("max_width/max_height 必须大于 0");
  }
  // YUV420/YUV444 都要求偶数宽高（奇数尺寸会撕裂色度平面）。
  if (config.max_width % 2 != 0 || config.max_height % 2 != 0) {
    return reject("max_width/max_height 必须为偶数");
  }
  if (config.fps == 0) {
    return reject("fps 必须大于 0");
  }
  if (config.bitrate_kbps == 0) {
    return reject("bitrate_kbps 必须大于 0");
  }
  if (config.keyframe_interval == 0) {
    return reject("keyframe_interval 必须大于 0（否则永远不出关键帧）");
  }
  if (config.capture_backend.empty()) {
    return reject("capture_backend 不能为空");
  }
  if (!IsKnownCodec(config.codec)) {
    return reject("codec 不是协议定义值");
  }
  if (!IsKnownCodec(config.fallback_codec)) {
    return reject("fallback_codec 不是协议定义值");
  }
  if (!IsKnownChroma(config.chroma)) {
    return reject("chroma 不是协议定义值");
  }
  if (!IsKnownInputMode(config.input_mode)) {
    return reject("input_mode 不是协议定义值");
  }
  if (reason != nullptr) {
    reason->clear();
  }
  return true;
}

}  // namespace nycdesk
