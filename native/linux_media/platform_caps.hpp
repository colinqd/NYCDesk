// X11 捕获 / VA-API 编码 / XTest 注入的能力探测。
//
// 三个函数的用途各不相同，不要把它们的返回值混为一谈：
//   * ProbeX11Capture()    —— 「这台机器上能不能抓屏」。W3.4 之后它背后是真实引擎
//                              （media_engine_linux.cpp），所以判据就是 XOpenDisplay：
//                              连不上 X 就一定抓不到，其余成分（XShm 可用性）只是优化，
//                              不参与「有没有能力」的判定。
//   * ProbeVaapiEncoder()  —— 「有没有可用的 VA-API H.264 **编码**入口」。它真的开
//                              /dev/dri/renderD*、vaInitialize、查 VAEntrypointEncSlice，
//                              任何一步失败都返回 NotSupported 并把原因写进 ProbeDetail()。
//                              注意：探测通过 ≠ 本交付能硬编 —— VAAPI 编码本体尚未实现
//                              （无 GPU 可验，见 README「什么能证明 / 什么不能证明」），
//                              所以 MediaEngine::QueryCaps 的 hardware 仍恒为 false。
//   * ProbeXTestInjection()—— 「这台机器的 X server 有没有 XTest 扩展」。真的开一条
//                              X 连接去问扩展；没有 DISPLAY / 扩展缺失都返回 NotSupported
//                              并写原因。「能抓帧」不能推出「能注入」，两者的失败模式不同
//                              （后者需要活动会话与焦点）。
//
// 为什么探测要带原因：容器里 ProbeVaapiEncoder 返回 NotSupported 是**预期**结果，
// 没有原因时「没有 /dev/dri」与「驱动不支持 H.264 编码」在日志里长得一模一样，
// 于是下一次有人拿真 GPU 一跑失败，还得从头写一遍探针。

#ifndef NYCDESK_LINUX_MEDIA_PLATFORM_CAPS_HPP_
#define NYCDESK_LINUX_MEDIA_PLATFORM_CAPS_HPP_

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace linux_media {

Status ProbeX11Capture() noexcept;
Status ProbeVaapiEncoder() noexcept;
Status ProbeXTestInjection() noexcept;

// 最近一次探测的可读原因（静态缓冲，只对诊断有意义，不做跨线程保证）。
// 例："no /dev/dri/renderD* node" / "vaInitialize: invalid VADisplay" / "vaapi ok (1.14) h264_enc"。
const char* ProbeDetail() noexcept;

}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_PLATFORM_CAPS_HPP_
