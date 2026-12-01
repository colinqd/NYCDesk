// 被控端摄像头后端（Linux）：本版不提供平台采集，如实返回 NotSupported。
//
// 为什么不能返回 Ok + nullptr：那是 Windows 的「MF 初始化成功，但本机一台设备都没有」，
// 主控端看到的是「这台机器没有摄像头」。Linux 上是**这一层还没实现**（v4l2 未接），
// 对用户的下一步完全不同 —— 前者换台机器，后者是等这一侧补齐。宿主据此打印
// `camera_backend ok=0 reason=NotSupported`，会话层把 state=Error 连同
// 「this platform build has no camera backend」一起回给主控端，不静默、也不冒充没设备。
//
// 为什么不做成「空后端 + Enumerate 返回空表」：那会让同一条 CAMERA_NO_DEVICE 同时表示
// 「没插摄像头」和「平台没实现」，而这两件事在日志里靠一张空表是分不开的。
//
// 将来接 v4l2 时替换本文件即可：接口在 common/media/camera.hpp，Win/Linux 两个实现
// 必须给同一份语义（枚举、独占、BGRA8 输出、Release 配对）。

#include <cstdio>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/camera.hpp"

namespace nycdesk {
namespace media {

Status CreateCameraBackend(CameraBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  // 不造对象：造出来就得有 Enumerate/Start 的语义，而本平台一个都没有。
  *out = nullptr;
  std::fprintf(stderr, "camera_backend platform=linux supported=0 reason=v4l2_not_implemented\n");
  return Status::NotSupported;
}

}  // namespace media
}  // namespace nycdesk
