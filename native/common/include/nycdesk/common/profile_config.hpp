// profile 参数解析：把生成物 `profiles_gen.hpp` 的参数表翻译成会话可直接用的值对象。
//
// 为什么需要这一层：参数表里 codec 优先级是**字符串**（"h264"/"h265"，来自 profiles.toml），
// 而会话层需要的是 protocol::Codec 枚举。转换必须只有一份实现，并且要能校验，
// 否则 A 处写 "H264"、B 处写 "h264" 就会各自"发布"一套不兼容的能力。
//
// 纪律：本文件**不出现任何 1920/1080/8000/12000 之类的数字**，全部取自 kProfile*。

#ifndef NYCDESK_COMMON_PROFILE_CONFIG_HPP_
#define NYCDESK_COMMON_PROFILE_CONFIG_HPP_

#include <cstdint>
#include <string>
#include <string_view>

#include "nycdesk/common/status.hpp"
#include "nycdesk/profiles_gen.hpp"

namespace nycdesk {

// 会话侧使用的 profile 快照（只读，按值传递）。
struct ProfileConfig {
  protocol::ProfileId id{protocol::ProfileId::Office};
  std::string_view name{};

  std::uint16_t max_width{0};
  std::uint16_t max_height{0};
  std::uint16_t fps{0};
  std::uint32_t bitrate_kbps{0};

  protocol::Codec codec{protocol::Codec::H264};
  protocol::Codec fallback_codec{protocol::Codec::H264};
  protocol::Chroma chroma{protocol::Chroma::Yuv420};
  protocol::InputMode input_mode{protocol::InputMode::Absolute};

  std::string capture_backend{};
  bool use_udp{false};
  std::uint16_t keyframe_interval{0};
  bool request_keyframe_on_gap{false};
};

// 按 ProfileId 读参数表。out 为空返回 InvalidArgument。
Status LoadProfile(protocol::ProfileId id, ProfileConfig* out);

// 校验参数是否自洽（供 CONFIG 消息协商后复用）。
// reason 非空时写入人类可读原因，便于日志。
bool IsProfileConfigValid(const ProfileConfig& config, std::string* reason = nullptr);

// profile 名字（"office" / "cad"），用于 wire 与日志。
std::string_view ProfileName(protocol::ProfileId id) noexcept;

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_PROFILE_CONFIG_HPP_
