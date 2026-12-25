// GPU 设备丢失看门狗的判据与恢复决策（NYCD-426）。
//
// 关键回归点：
//   * 只有 DXGI 设备级错误码算设备丢失；S_OK / 普通失败不许触发重启（否则正常机器会被反复重启）；
//   * 设备丢失 → 普通重启；刚因设备丢失重启过又丢 → 升级到软件渲染（防重启风暴）；
//   * 健康跑够 60 秒 → 清闸门（下一次丢失仍走普通重启，不永久降级）；
//   * 闸门清掉后再次丢失 → 普通重启；
//   * 日志行带原始 HRESULT 与动作，便于 grep。

#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/common/gpu_loss.hpp"

TEST(gpu_loss_classifies_dxgi_device_errors) {
  CHECK(nycdesk::IsGpuDeviceLostReason(nycdesk::kDxgiErrorDeviceRemoved));
  CHECK(nycdesk::IsGpuDeviceLostReason(nycdesk::kDxgiErrorDeviceHung));
  CHECK(nycdesk::IsGpuDeviceLostReason(nycdesk::kDxgiErrorDeviceReset));
  CHECK(nycdesk::IsGpuDeviceLostReason(nycdesk::kDxgiErrorDriverInternalError));
  CHECK(!nycdesk::IsGpuDeviceLostReason(0));
  CHECK(!nycdesk::IsGpuDeviceLostReason(static_cast<long>(0x80004005)));
  CHECK(!nycdesk::IsGpuDeviceLostReason(static_cast<long>(0x887A0001)));
}

TEST(gpu_loss_values_match_dxgi_header) {
  // 数值必须与 dxgi.h 一致（common 不能 include Windows 头，所以这里逐值钉住）。
  CHECK_EQ(nycdesk::kDxgiErrorDeviceRemoved, static_cast<long>(0x887A0005));
  CHECK_EQ(nycdesk::kDxgiErrorDeviceHung, static_cast<long>(0x887A0006));
  CHECK_EQ(nycdesk::kDxgiErrorDeviceReset, static_cast<long>(0x887A0007));
  CHECK_EQ(nycdesk::kDxgiErrorDriverInternalError, static_cast<long>(0x887A0020));
}

TEST(gpu_loss_decides_relaunch_or_software) {
  CHECK(nycdesk::DecideGpuLossAction(false) == nycdesk::GpuLossAction::kRelaunch);
  CHECK(nycdesk::DecideGpuLossAction(true) == nycdesk::GpuLossAction::kRelaunchSoftware);
}

TEST(gpu_loss_watchdog_state_healthy_does_nothing) {
  nycdesk::GpuLossWatchdogState state(false);
  CHECK(state.OnPoll(0, 1000) == nycdesk::GpuLossAction::kNone);
  CHECK(state.OnPoll(0, 61000) == nycdesk::GpuLossAction::kNone);
  CHECK(!state.guard_cleared());
}

TEST(gpu_loss_watchdog_state_relaunch_on_loss) {
  nycdesk::GpuLossWatchdogState state(false);
  CHECK(state.OnPoll(0, 1000) == nycdesk::GpuLossAction::kNone);
  CHECK(state.OnPoll(nycdesk::kDxgiErrorDeviceRemoved, 3000) == nycdesk::GpuLossAction::kRelaunch);
}

TEST(gpu_loss_watchdog_state_escalates_when_guard_set) {
  nycdesk::GpuLossWatchdogState state(true);
  CHECK(state.OnPoll(0, 1000) == nycdesk::GpuLossAction::kNone);
  CHECK(state.OnPoll(nycdesk::kDxgiErrorDeviceRemoved, 3000) ==
        nycdesk::GpuLossAction::kRelaunchSoftware);
}

TEST(gpu_loss_watchdog_state_clears_guard_after_healthy_window) {
  nycdesk::GpuLossWatchdogState state(true);
  CHECK(state.OnPoll(0, 1000) == nycdesk::GpuLossAction::kNone);
  CHECK(state.OnPoll(0, 1000 + nycdesk::kGpuRelaunchGuardClearMs - 1) ==
        nycdesk::GpuLossAction::kNone);
  CHECK(state.OnPoll(0, 1000 + nycdesk::kGpuRelaunchGuardClearMs) ==
        nycdesk::GpuLossAction::kClearGuard);
  CHECK(state.guard_cleared());
  // 清掉之后再次丢失：走普通重启，不永久降级。
  CHECK(state.OnPoll(nycdesk::kDxgiErrorDeviceRemoved,
                     1000 + nycdesk::kGpuRelaunchGuardClearMs + 5000) ==
        nycdesk::GpuLossAction::kRelaunch);
  // 清闸门只报一次。
  CHECK(state.OnPoll(0, 1000 + nycdesk::kGpuRelaunchGuardClearMs + 6000) ==
        nycdesk::GpuLossAction::kNone);
}

TEST(gpu_loss_log_format) {
  const std::string log =
      nycdesk::FormatGpuLossLog(nycdesk::kDxgiErrorDeviceRemoved, nycdesk::GpuLossAction::kRelaunch);
  CHECK(log.find("gpu_watchdog device_lost reason=0x887A0005 action=relaunch") != std::string::npos);
  const std::string software =
      nycdesk::FormatGpuLossLog(nycdesk::kDxgiErrorDeviceReset, nycdesk::GpuLossAction::kRelaunchSoftware);
  CHECK(software.find("action=relaunch_software") != std::string::npos);
}
