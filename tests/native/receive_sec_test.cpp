// 常驻会话接收时长预算的契约单测：默认不限时，显式配置才启用运行时长上限。
#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/session/receive_budget.hpp"

namespace {

using nycdesk::session::ParseReceiveSecSetting;
using nycdesk::session::ResolveReceiveSec;
using nycdesk::session::kUnlimitedReceiveSec;

}  // namespace

// 默认：未配置/非法配置时不限时。连接超时改动不得改变常驻会话寿命。
TEST(receive_sec_default_is_unbounded) {
  CHECK_EQ(ResolveReceiveSec(ParseReceiveSecSetting("")), kUnlimitedReceiveSec);
  CHECK_EQ(ResolveReceiveSec(0), kUnlimitedReceiveSec);
}

// 显式配置：配多少就是多少；连接建立超时与运行时长互不影响。
TEST(receive_sec_configured_wins) {
  CHECK_EQ(ResolveReceiveSec(ParseReceiveSecSetting("45")), 45u);
  CHECK_EQ(ResolveReceiveSec(45), 45u);
  CHECK_EQ(ResolveReceiveSec(1), 1u);
  CHECK_EQ(ResolveReceiveSec(600), 600u);
}

// 配置写错一律回到不限时默认，不把连接超时折算成运行时长。
TEST(receive_sec_bad_setting_falls_back_to_unbounded) {
  const char* bad[] = {"", "   ", "0", "-3", "1.5", "45s", "abc", "0x10", "+7"};
  for (const char* text : bad) {
    CHECK_EQ(ParseReceiveSecSetting(text), 0);
    CHECK_EQ(ResolveReceiveSec(ParseReceiveSecSetting(text)), kUnlimitedReceiveSec);
  }
}

// 上限一天：把毫秒数误填成秒数（90000）时不会变成 25 小时的会话。
TEST(receive_sec_above_one_day_is_rejected) {
  CHECK_EQ(ParseReceiveSecSetting("90000"), 0);
  CHECK_EQ(ParseReceiveSecSetting("86400"), 86400);
  CHECK_EQ(ParseReceiveSecSetting("86401"), 0);
  CHECK_EQ(ResolveReceiveSec(ParseReceiveSecSetting("90000")), kUnlimitedReceiveSec);
}

// 首尾空白容忍（Windows 上 set VAR=90 之后常见的行尾空格）。
TEST(receive_sec_setting_trims_spaces) {
  CHECK_EQ(ParseReceiveSecSetting(" 90 "), 90);
  CHECK_EQ(ParseReceiveSecSetting("\t120\t"), 120);
}

// 显式时长不受握手预算影响：这里不再接受 timeout_ms 参数。
TEST(receive_sec_is_independent_from_connection_timeout) {
  CHECK_EQ(ResolveReceiveSec(90), 90u);
}
