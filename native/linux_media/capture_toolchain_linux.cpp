// capture 级的构建期工具链事实实现（见 capture_toolchain.hpp 的为什么）。
//
// 这个文件唯一的职责是把「依赖装没装对」变成链接期/运行期可判定的事实：
//   1. 四个头必须存在（Xlib / XShm / XTest / va）：缺一个就编译失败；
//   2. libXext 与 libXtst 必须能链上：下面两个签名一致的函数指针取的是真实符号地址；
//   3. 版本号从头部宏取，交给 W3.8 判断是否需要重新验证编码路径。
// 它不做任何探测成功与否的判断，也不 open display / /dev/dri。

#include "capture_toolchain.hpp"

#include <va/va.h>
#include <va/va_version.h>

#include <X11/Xlib.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/XTest.h>

namespace nycdesk {
namespace linux_media {
namespace {

// volatile 是刻意的：普通函数指针在优化后可能被折叠成常量 true，编译器就不再要求
// libXext/libXtst 出现在链接行里 —— 那正是这道闸门要防的「缺库也能绿」。
Bool (*volatile kXshmQuery)(Display* dpy) = &XShmQueryExtension;
Bool (*volatile kXtestQuery)(Display* dpy, int* event_base, int* error_base, int* major, int* minor) =
    &XTestQueryExtension;

}  // namespace

CaptureToolchain GetCaptureToolchain() noexcept {
  CaptureToolchain info{};
  info.xlib_spec_release = XlibSpecificationRelease;
  info.libva_major = VA_MAJOR_VERSION;
  info.libva_minor = VA_MINOR_VERSION;
  info.xshm_linked = kXshmQuery != nullptr;
  info.xtest_linked = kXtestQuery != nullptr;
  return info;
}

}  // namespace linux_media
}  // namespace nycdesk
