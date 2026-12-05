// 服务的 SCM 真状态与启停（「远程解锁开关」的**唯一**真值来源）。
//
// 为什么开关是 SCM 启停而不是进程内一个标志：用户的原话是「我需要管的是是否停掉服务本身」。
// 停掉服务 = 那条命名管道上根本没人接——不会有人读口令、不会有人往登录界面输入、连
// 密钥握手都不发生。比「服务常驻但自己判断要不要干活」强的地方是：**关掉的语义是机器
// 层面的**，不依赖服务进程里的任何一个布尔量被正确维护。
//
// 为什么客户端点开关不该弹 UAC：启停服务默认需要管理员。安装时那一次提权里，除了登记
// 服务，还把 SERVICE_START / SERVICE_STOP / SERVICE_QUERY_STATUS / SERVICE_INTERROGATE
// 授予**安装者本人的账户**（不是 BUILTIN\Users），之后同账户的宿主进程就能直接启停。
// 权限没授成功（组策略改回、服务是别人装的）时，这里必须回「需要管理员权限」这种能读懂
// 的原因，而不是一个静默失败。

#ifndef NYCDESK_UNLOCK_SERVICE_STATE_HPP_
#define NYCDESK_UNLOCK_SERVICE_STATE_HPP_

#include <cstdint>
#include <string>

#include "nycdesk/common/status.hpp"
#include "nycdesk/unlock/control.hpp"

namespace nycdesk {
namespace unlock {

// 服务此刻在 SCM 眼里的样子。NotInstalled 与 AccessDenied 必须分开：
// 前者要去装，后者要去补授权——处置完全不同的两件事。
enum class ServiceState : std::uint8_t {
  Running = 0,
  Stopped = 1,
  StartPending = 2,
  StopPending = 3,
  NotInstalled = 4,
  AccessDenied = 5,
  Unknown = 6,
};

const char* ServiceStateName(ServiceState state) noexcept;

struct ServiceStatusInfo {
  ServiceState state{ServiceState::Unknown};
  // 人类可读原因（永远非空：UI 要能直接把这一句显示给用户）。
  std::string reason;
  // 平台原始错误码（GetLastError；0 表示没有）。
  std::uint32_t win32_error{0};
  // 开机是否自启（AUTO_START）。只用于诊断与文档，不参与开关判断：
  // 判断「现在开不开」只看 state。
  bool auto_start{false};
  // SCM 里现在登记的 binPath（QueryServiceConfig 的原样，可能带引号）。
  // 空 = 服务不在或查不到。install 靠它判断「这次是迁移还是幂等重写」：
  // 登记在别的目录时，跳过就等于机器上一直跑着旧位置那份（NYCD-155）。
  std::string binary_path;
};

// 查服务真状态。只请求 SERVICE_QUERY_STATUS（不需要更高权限）。
ServiceStatusInfo QueryServiceState(const std::string& service_name = kServiceName);

// 启动 / 停止，并**等到真的到达目标状态**（最多 timeout_ms）。
// 成功 = 状态已是 Running / Stopped；失败时 *out 里带可读原因（含「需要管理员权限」）。
Status StartService(const std::string& service_name, ServiceStatusInfo* out,
                    std::uint32_t timeout_ms = 10000);
Status StopService(const std::string& service_name, ServiceStatusInfo* out,
                   std::uint32_t timeout_ms = 10000);

// 把启停/查询权限授予**当前进程的账户**（安装路径专用，调用者必须已在提权上下文中）。
// 这是「一次授权换长期不弹 UAC」的唯一一处实现；安装脚本装完必须调用它。
Status GrantServiceControlToCurrentUser(const std::string& service_name, std::string* detail);

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_SERVICE_STATE_HPP_
