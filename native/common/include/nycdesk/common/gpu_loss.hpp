// GPU 设备丢失（DXGI_ERROR_DEVICE_REMOVED / EGL_CONTEXT_LOST）的判据与恢复决策 —— 纯逻辑，不碰 OS。
//
// 为什么需要（NYCD-426）：Flutter Windows 引擎（3.29.3）在混合显卡笔记本上跑在独显（默认适配器）
// 上，Modern Standby 把独显断电后 D3D11 设备被移除，引擎不重建设备/上下文，窗口从此停在最后一帧
// （本机现场是整块黑），进程与 Dart isolate 都活着、窗口消息也响应，只有重启进程才能恢复
// （flutter/flutter#196597、#198615、#124194）。宿主 WGC 捕获没问题 —— 它抓到的就是屏幕上那块黑。
//
// 所以 runner 需要自己看门狗：在默认适配器上建一个哨兵 D3D11 设备，定时问
// GetDeviceRemovedReason()；一旦设备丢失就重启进程（新进程建新设备）。本文件只放
// 「什么算设备丢失、重启还是升级到软件渲染、什么时候清掉防重启风暴的闸门」这些纯逻辑，
// OS 调用（D3D11CreateDevice / GetDeviceRemovedReason / CreateProcessW）留在 runner。
#ifndef NYCDESK_COMMON_GPU_LOSS_HPP_
#define NYCDESK_COMMON_GPU_LOSS_HPP_

#include <cstdint>
#include <cstdio>
#include <string>

namespace nycdesk {

// DXGI 设备级 HRESULT（dxgi.h 的值；common 不能 include Windows 头，所以在这里按数值写，
// 单测逐值钉住）。GetDeviceRemovedReason() 返回 S_OK 表示设备还在。
constexpr long kDxgiErrorDeviceRemoved = static_cast<long>(0x887A0005);
constexpr long kDxgiErrorDeviceHung = static_cast<long>(0x887A0006);
constexpr long kDxgiErrorDeviceReset = static_cast<long>(0x887A0007);
constexpr long kDxgiErrorDriverInternalError = static_cast<long>(0x887A0020);

inline bool IsGpuDeviceLostReason(long reason) {
  return reason == kDxgiErrorDeviceRemoved || reason == kDxgiErrorDeviceHung ||
         reason == kDxgiErrorDeviceReset || reason == kDxgiErrorDriverInternalError;
}

// 看门狗每拍的动作。
enum class GpuLossAction : std::uint8_t {
  kNone = 0,              ///< 设备还在（或还没到清闸门的时间）
  kClearGuard = 1,        ///< 设备健康跑够久：清掉 NYCDESK_GPU_RELAUNCH，下一次丢失走普通重启
  kRelaunch = 2,          ///< 设备丢失：普通重启进程（新 D3D11 设备）
  kRelaunchSoftware = 3,  ///< 刚因设备丢失重启过又丢：升级到软件渲染（SwiftShader，不再依赖 D3D11）
};

inline const char* GpuLossActionName(GpuLossAction action) {
  switch (action) {
    case GpuLossAction::kNone:
      return "none";
    case GpuLossAction::kClearGuard:
      return "clear_guard";
    case GpuLossAction::kRelaunch:
      return "relaunch";
    case GpuLossAction::kRelaunchSoftware:
      return "relaunch_software";
  }
  return "?";
}

// 防重启风暴：刚因设备丢失重启过（环境变量 NYCDESK_GPU_RELAUNCH=1）又立刻丢，说明新设备也活不了
// （GPU 被禁用/驱动彻底坏了），再普通重启只会无限循环 —— 升级到软件渲染。
// 反过来，新进程健康跑够 kGpuRelaunchGuardClearMs 后清掉闸门：下一次 Modern Standby 丢失
// 仍然走普通重启（新设备通常能用），不会因为几天前重启过一次就永久降级到软件渲染。
constexpr std::uint64_t kGpuRelaunchGuardClearMs = 60000;

inline GpuLossAction DecideGpuLossAction(bool relaunch_guard_set) {
  return relaunch_guard_set ? GpuLossAction::kRelaunchSoftware : GpuLossAction::kRelaunch;
}

inline bool ShouldClearGpuRelaunchGuard(bool relaunch_guard_set, bool already_cleared,
                                        std::uint64_t healthy_ms) {
  return relaunch_guard_set && !already_cleared && healthy_ms >= kGpuRelaunchGuardClearMs;
}

// 看门狗状态机：把「第一拍记时、健康够久清闸门、设备丢失给动作」收在一处，runner 只喂
// (reason, now_ms) 并执行返回的动作。纯逻辑、无 OS 调用，单测直接钉。
class GpuLossWatchdogState {
 public:
  explicit GpuLossWatchdogState(bool relaunch_guard_set) : relaunch_guard_set_(relaunch_guard_set) {}

  GpuLossAction OnPoll(long removed_reason, std::uint64_t now_ms) {
    if (!started_) {
      started_ = true;
      started_ms_ = now_ms;
    }
    if (IsGpuDeviceLostReason(removed_reason)) {
      return DecideGpuLossAction(relaunch_guard_set_ && !guard_cleared_);
    }
    if (ShouldClearGpuRelaunchGuard(relaunch_guard_set_, guard_cleared_, now_ms - started_ms_)) {
      guard_cleared_ = true;
      return GpuLossAction::kClearGuard;
    }
    return GpuLossAction::kNone;
  }

  bool relaunch_guard_set() const { return relaunch_guard_set_; }
  bool guard_cleared() const { return guard_cleared_; }

 private:
  bool relaunch_guard_set_ = false;
  bool guard_cleared_ = false;
  bool started_ = false;
  std::uint64_t started_ms_ = 0;
};

inline std::string FormatGpuLossLog(long reason, GpuLossAction action) {
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "gpu_watchdog device_lost reason=0x%08lX action=%s",
                static_cast<unsigned long>(reason), GpuLossActionName(action));
  return std::string(buffer);
}

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_GPU_LOSS_HPP_
