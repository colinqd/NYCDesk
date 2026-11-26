// 构建期工具链事实：这一级到底链上了哪些 X11 / VA-API 组件（W3.1 环境闸门）。
//
// 为什么需要它：capture 级的三个 Probe* 目前一律返回 NotSupported（真实实现属 W3.8），
// 于是「这一级能编出来」本身没有任何可观测证据 —— 就算镜像里少装 libva-dev，只要没人
// 引用 va.h，构建照样绿。这里把「头文件在、库链得上、版本号是多少」变成运行期可断言的
// 数值：装错依赖时它先在编译/链接期红，装对了才轮到 W3.8 去写真正的捕获。
//
// 边界：这些是**环境事实**，不是能力声明。xshm_linked=true 只说明 libXext 链上了，
// 不说明这台机器有 X server、有共享内存段、有 VA-API 渲染节点。

#ifndef NYCDESK_LINUX_MEDIA_CAPTURE_TOOLCHAIN_HPP_
#define NYCDESK_LINUX_MEDIA_CAPTURE_TOOLCHAIN_HPP_

namespace nycdesk {
namespace linux_media {

struct CaptureToolchain {
  // XlibSpecificationRelease（Xlib.h 的编译期常量）：X11R6 = 6。
  unsigned xlib_spec_release;
  // VA-API 头里的 MAJOR/MINOR（va_version.h）：ABI 主版本变了就得重新验证整条编码路径。
  unsigned libva_major;
  unsigned libva_minor;
  // 两个扩展查询入口是否真的链上了 —— 取的是符号地址，不是宏，所以链接期就会红。
  bool xshm_linked;
  bool xtest_linked;
};

// 纯函数：返回值由编译期宏 + 静态符号地址决定，不碰 X server、不碰 /dev/dri。
CaptureToolchain GetCaptureToolchain() noexcept;

}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_CAPTURE_TOOLCHAIN_HPP_
