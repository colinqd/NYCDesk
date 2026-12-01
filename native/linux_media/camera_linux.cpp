// 被控端摄像头（Linux）：**本版不提供平台采集**，如实返回 NotSupported。
//
// 为什么现在必须有这个文件：`native/host/main.cpp` 的 `--allow-camera` 路径会无条件调用
// `media::CreateCameraBackend`（摄像头是 schema_rev 21 的第二路流），而这个符号以前只在
// `native/win_media/camera_mf.cpp` 里定义。于是 **Linux 宿主从摄像头接入那天起就链接失败**
// （`undefined reference to nycdesk::media::CreateCameraBackend`），只是没人在这条路径上
// 编过 Linux 宿主。2026-12-01（NYCD-82）验「native/common 的改动两边都能编」时撞到。
//
// 为什么是 NotSupported 而不是 Ok + nullptr：
//   `Ok + nullptr` 的契约是「这台机器上**没有插摄像头**」（用户该去插一个）；
//   `NotSupported` 是「这个平台**没有这个能力**」（用户该换一台机器或等实现）。
//   两种"没有"必须分得开，否则主控端会把「Linux 宿主不支持摄像头」报成「对方没插摄像头」，
//   用户会去翻设备管理器。与 local_input_linux.cpp 是同一条纪律。
//
// 将来接 V4L2 时替换本文件即可（接口不变）。

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/camera.hpp"

namespace nycdesk {
namespace media {

Status CreateCameraBackend(CameraBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  return Status::NotSupported;
}

}  // namespace media
}  // namespace nycdesk
