// 常驻会话接收时长预算的契约单测：默认值不许变，显式配置才生效。
//
// 为什么这条要有单测：`receive_sec` 决定桌面壳一次会话能活多久。默认从 15 秒被
// 顺手改成别的值，视觉验收（V-D-06 那种「一个会话内连拍四张」）会忽然能用，
// 而普通用户每次连上的会话寿命也跟着变了——这是一条**行为契约**，不能只靠
// 起一次 GUI、盯 15 秒看会不会自己断来验证。
#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/session/receive_budget.hpp"

namespace {

using nycdesk::session::ParseReceiveSecSetting;
using nycdesk::session::ResolveReceiveSec;

constexpr std::uint32_t kDesktopTimeoutMs = 15000;  // 桌面壳 FfiPairingGateway 的默认 timeout

}  // namespace

// 默认：未配置 + 桌面壳默认 15 秒超时 → 15 秒。这条钉住「默认行为不变」。
TEST(receive_sec_default_is_fifteen_seconds) {
  CHECK_EQ(ResolveReceiveSec(ParseReceiveSecSetting(""), kDesktopTimeoutMs), 15u);
  CHECK_EQ(ResolveReceiveSec(0, kDesktopTimeoutMs), 15u);
}

// 显式配置：配多少就是多少，不受 timeout 影响。
TEST(receive_sec_configured_wins) {
  CHECK_EQ(ResolveReceiveSec(ParseReceiveSecSetting("45"), kDesktopTimeoutMs), 45u);
  CHECK_EQ(ResolveReceiveSec(45, kDesktopTimeoutMs), 45u);
  CHECK_EQ(ResolveReceiveSec(1, 3600u), 1u);        // 配置比 timeout 短也照配置走
  CHECK_EQ(ResolveReceiveSec(600, 15000u), 600u);   // 比默认长才对 V-D-06 有意义
}

// 配置写错一律退回默认，不能造出「收到 0 秒就退」的会话。
TEST(receive_sec_bad_setting_falls_back_to_default) {
  const char* bad[] = {"", "   ", "0", "-3", "1.5", "45s", "abc", "0x10", "+7"};
  for (const char* text : bad) {
    CHECK_EQ(ParseReceiveSecSetting(text), 0);
    CHECK_EQ(ResolveReceiveSec(ParseReceiveSecSetting(text), kDesktopTimeoutMs), 15u);
  }
}

// 上限一天：把毫秒数误填成秒数（90000）时不会变成 25 小时的会话。
TEST(receive_sec_above_one_day_is_rejected) {
  CHECK_EQ(ParseReceiveSecSetting("90000"), 0);
  CHECK_EQ(ParseReceiveSecSetting("86400"), 86400);
  CHECK_EQ(ParseReceiveSecSetting("86401"), 0);
  CHECK_EQ(ResolveReceiveSec(ParseReceiveSecSetting("90000"), kDesktopTimeoutMs), 15u);
}

// 首尾空白容忍（Windows 上 set VAR=90 之后常见的行尾空格）。
TEST(receive_sec_setting_trims_spaces) {
  CHECK_EQ(ParseReceiveSecSetting(" 90 "), 90);
  CHECK_EQ(ParseReceiveSecSetting("\t120\t"), 120);
}

// timeout 折算：不足 1 秒按 1 秒（与改造前的行为一致），整秒向下取整。
TEST(receive_sec_timeout_floor_kept) {
  CHECK_EQ(ResolveReceiveSec(0, 0u), 1u);
  CHECK_EQ(ResolveReceiveSec(0, 999u), 1u);
  CHECK_EQ(ResolveReceiveSec(0, 1000u), 1u);
  CHECK_EQ(ResolveReceiveSec(0, 2000u), 2u);
  CHECK_EQ(ResolveReceiveSec(0, 9999u), 9u);
}
