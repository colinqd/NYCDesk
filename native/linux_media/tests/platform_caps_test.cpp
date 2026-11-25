// platform_caps 套件：W3 的 X11 / VA-API / XTest 探测骨架必须如实报告未支持。
//
// 这个用例的价值不是「测出功能」，而是把「不许伪造能力」写成可执行断言：
// 谁把返回值改成 Ok 而没接真实实现，ctest 立刻红。

#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "platform_caps.hpp"

namespace {

using nycdesk::Status;
using nycdesk::linux_media::ProbeVaapiEncoder;
using nycdesk::linux_media::ProbeX11Capture;
using nycdesk::linux_media::ProbeXTestInjection;

}  // namespace

TEST(platform_caps_deferred_returns_not_supported) {
  CHECK_EQ(ProbeX11Capture(), Status::NotSupported);
  CHECK_EQ(ProbeVaapiEncoder(), Status::NotSupported);
  CHECK_EQ(ProbeXTestInjection(), Status::NotSupported);
}
