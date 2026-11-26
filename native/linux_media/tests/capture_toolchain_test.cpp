// capture_toolchain 套件：capture 级的依赖闸门必须真的在链上行。
//
// 这组断言不是为了「测出功能」，而是把「缺 libva-dev / libXtst 时构建不该绿」写成
// 可执行证据：库没链上时要么编译/链接先失败，要么这里的断言红。
// 注意它证明的是**构建环境**，不是运行时能力 —— 见 capture_toolchain.hpp 的边界说明。

#include "mini_test.hpp"

#include "capture_toolchain.hpp"

namespace {

using nycdesk::linux_media::CaptureToolchain;
using nycdesk::linux_media::GetCaptureToolchain;

}  // namespace

TEST(capture_toolchain_reports_x11_and_xtest_linkage) {
  const CaptureToolchain info = GetCaptureToolchain();
  // X11R6 = 6；XShm 自 X11R5 起提供，低于 5 的 Xlib 不可能有 XShmQueryExtension。
  CHECK(info.xlib_spec_release >= 5u);
  CHECK(info.xshm_linked);
  CHECK(info.xtest_linked);
}

TEST(capture_toolchain_reports_libva_version) {
  const CaptureToolchain info = GetCaptureToolchain();
  // VA-API 的 ABI 主版本只有 1；不认识的主版本说明镜像里装的是别的世代。
  CHECK_EQ(info.libva_major, 1u);
  CHECK(info.libva_minor >= 1u);
}
