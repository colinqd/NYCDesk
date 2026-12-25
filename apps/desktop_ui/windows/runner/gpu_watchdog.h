#ifndef RUNNER_GPU_WATCHDOG_H_
#define RUNNER_GPU_WATCHDOG_H_

#include <d3d11.h>
#include <wrl/client.h>

// 哨兵 D3D11 设备：与 Flutter/ANGLE 默认选中的适配器一致（D3D_DRIVER_TYPE_HARDWARE 的默认适配器），
// 定时问 GetDeviceRemovedReason()。设备丢失（Modern Standby 把独显断电 / 驱动重置 / GPU 被禁用）
// 时返回 DXGI 错误码，由 FlutterWindow 重启进程恢复（见 nycdesk/common/gpu_loss.hpp 的说明）。
class GpuWatchdog {
 public:
  // 建哨兵设备；失败（无 D3D11 / 驱动异常）返回 false，看门狗不启用（不拦启动）。
  bool Start();
  // 设备还在返回 0（S_OK）；设备丢失返回 DXGI 错误码；未启用返回 0。
  long Poll() const;
  void Stop();

 private:
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
};

#endif  // RUNNER_GPU_WATCHDOG_H_
