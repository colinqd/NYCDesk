// 采集后端的共用判据（schema_rev 24，NYCD-154）。
//
// 为什么要有它：摄像头与麦克风两个会话状态机是**同构**的（同意 → 幂等 → 设备解析 → 起流 →
// 失败分类），其中三段与"哪一路"完全无关，改前分别在 camera_session.cpp 与 audio_session.cpp
// 里各写一遍：设备表的授权闸门、Acquire 的入参/状态闸门、停了又停。复制三份的代价不是行数，
// 而是它们会各自演化出不同的语义（比如某天有人只在音频那侧加了 `streaming()` 判定）。
//
// 只收"与流类型无关"的判据；一旦涉及 camera_id/audio_id、码率降档、错误码映射，就留在各自的
// 会话状态机里 —— 那些**本来就不该**统一，两条流的同意开关与失败原因都不是一件事。

#ifndef NYCDESK_SESSION_STREAM_BACKEND_HPP_
#define NYCDESK_SESSION_STREAM_BACKEND_HPP_

#include <vector>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace session {

// 设备表：未授权或没有后端时返回**空表 + Ok**（"这台机器上没有可列的东西"不是错误；
// 而设备表本身就是隐私，未授权时连 Enumerate 都不该被调用）。
template <typename Backend, typename DeviceInfo>
Status ListGatedDevices(bool allowed, Backend* backend, std::vector<DeviceInfo>* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  out->clear();
  if (!allowed || backend == nullptr) {
    return Status::Ok;
  }
  return backend->Enumerate(out);
}

// 停采集：没在跑也当成功（调用方据此确认设备已释放，所以必须幂等）。
template <typename Backend>
void StopIfRunning(Backend* backend) {
  if (backend != nullptr && backend->running()) {
    (void)backend->Stop();
  }
}

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_STREAM_BACKEND_HPP_
