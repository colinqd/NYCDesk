#include "gpu_watchdog.h"

#include <cstdio>
#include <string>

#include "runner_log.h"

namespace {

std::string HexHr(HRESULT hr) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "0x%08lX", static_cast<unsigned long>(hr));
  return std::string(buffer);
}

}  // namespace

bool GpuWatchdog::Start() {
  Stop();
  D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
  const HRESULT hr = ::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                         D3D11_SDK_VERSION, device_.ReleaseAndGetAddressOf(), &level,
                                         nullptr);
  if (FAILED(hr)) {
    LogRunnerLine("gpu_watchdog unavailable hr=" + HexHr(hr));
    return false;
  }
  return true;
}

long GpuWatchdog::Poll() const {
  if (device_ == nullptr) {
    return 0;
  }
  return static_cast<long>(device_->GetDeviceRemovedReason());
}

void GpuWatchdog::Stop() { device_.Reset(); }
