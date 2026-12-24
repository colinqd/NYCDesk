// platform_caps 套件：三个能力探测必须**如实**报告本机事实。
//
// 2026-11-27（W3.4）这里改了两条断言的语义，不是为了让测试变绿：
//   1. ProbeX11Capture：W3.3 之前固定返回 NotSupported，含义是「本平台还没有可用的
//      媒体引擎」。引擎（media_engine_linux.cpp）落地之后它改为回答「这台机器现在能不能
//      抓屏」，判据是 XOpenDisplay。所以断言也从「一律 NotSupported」改成**两条分支都断言**：
//      有 DISPLAY 必须 Ok、没有 DISPLAY 必须 NotSupported —— 不允许「有也行没有也行」。
//   2. ProbeVaapiEncoder：原来是写死的 NotSupported，现在是真的探测（开渲染节点 +
//      vaInitialize + 查 VAEntrypointEncSlice）。容器里没有 /dev/dri，预期结果仍是
//      NotSupported，但**判据换成了「有没有渲染节点」**，否则这条用例在真 GPU 机器上
//      会变成永远绿不了的假验收。
//      ⚠ 探测通过 ≠ 能硬编：VAAPI 编码本体尚未实现，所以 MediaEngine::QueryCaps 的
//      hardware 恒为 false（见 platform_caps.hpp）。
//   3. ProbeXTestInjection：XTest 注入属 W3.8，仍是固定 NotSupported。

#include "media_test_support.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "platform_caps.hpp"
#include "x11_display_opener.hpp"
#include "x11_test_env.hpp"

#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

using nycdesk::Status;
using nycdesk::linux_media::ProbeDetail;
using nycdesk::linux_media::ProbeVaapiEncoder;
using nycdesk::linux_media::ProbeX11Capture;
using nycdesk::linux_media::ProbeXTestInjection;

}  // namespace

TEST(platform_caps_x11_capture_matches_display) {
  const char* display = std::getenv("DISPLAY");
  const bool has_display = display != nullptr && display[0] != '\0';
  const Status probed = ProbeX11Capture();
  std::printf("  DISPLAY=%s x11=%s detail=%s\n", has_display ? display : "(unset)",
              nycdesk::StatusName(probed), ProbeDetail());
  if (has_display) {
    // 有 DISPLAY 却连不上（X server 已退出/权限拒绝）会在这里红：这正是要的，
    // 「探测说能抓、抓的时候连不上」是最贵的一类谎。
    CHECK_EQ(probed, Status::Ok);
  } else {
    CHECK_EQ(probed, Status::NotSupported);
  }
}

TEST(platform_caps_vaapi_follows_render_node) {
  const bool has_node = nycdesk::linux_media::test_support::HasRenderNode();
  const Status probed = ProbeVaapiEncoder();
  std::printf("  render_node=%d vaapi=%s detail=%s\n", has_node ? 1 : 0,
              nycdesk::StatusName(probed), ProbeDetail());
  if (has_node) {
    // 有节点时不断言具体结论：驱动可能只支持解码，可能没装 media 栈。但探测必须给出
    // 明确答案（不是 Internal 万能错），并且必须留下原因。
    CHECK(probed != Status::Internal);
  } else {
    CHECK_EQ(probed, Status::NotSupported);
    // 「不能开」有两档，原因字符串必须分开：节点不存在（装驱动/没有 GPU 的方向）与
    // 节点存在但当前用户打不开（加 render 组的方向）。2026-12-02 在 WSL 里实测撞到后者，
    // 探测报的却是"没有节点"，照它去装驱动永远修不好。这两条断言让"说错方向"变成红灯。
    const std::string detail = ProbeDetail();
    if (nycdesk::linux_media::test_support::AnyRenderNodeExists()) {
      CHECK(detail.find("not openable") != std::string::npos);
    } else {
      CHECK_EQ(detail, std::string("no /dev/dri/renderD* node"));
    }
  }
}

TEST(platform_caps_xtest_follows_display) {
  // 注入实现落地后（W3.8），这条探测的语义是「这台机器现在能不能注入」：有 DISPLAY 且
  // X server 有 XTest 扩展 → Ok，没有 DISPLAY → NotSupported。与 ProbeX11Capture 同口径。
  //
  // 它**不是**「能注入进活动会话」的证明：那需要一条活的会话、焦点与真实桌面，属真机验证。
  const char* display = std::getenv("DISPLAY");
  const bool has_display = display != nullptr && display[0] != 0;
  const Status probed = ProbeXTestInjection();
  std::printf("  DISPLAY=%s xtest=%s detail=%s\n", has_display ? display : "(unset)",
              nycdesk::StatusName(probed), ProbeDetail());
  if (has_display) {
    CHECK_EQ(probed, Status::Ok);
  } else {
    CHECK_EQ(probed, Status::NotSupported);
  }
}

// 探测路径同样要由 XioGuard 接住 IO 错误（NYCD-352 F-08）。
TEST(platform_caps_probes_survive_x_io_error) {
  const char* display = std::getenv("DISPLAY");
  if (display == nullptr || display[0] == '\0') {
    return;  // 没有 X 时这条路径不成立；有 X 的环境（CI 的 Xvfb）必须跑到。
  }
  nycdesk::linux_media::ScopedDisplayOpener opener(
      &nycdesk::linux_media::x11_test::OpenDisplayWithDeadFd);
  CHECK_EQ(ProbeX11Capture(), Status::NotSupported);
  CHECK_EQ(ProbeXTestInjection(), Status::NotSupported);
}
