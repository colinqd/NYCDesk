// 服务状态的稳定名字（纯逻辑，无平台头）。
//
// 为什么单独一个文件：这个名字既被 `--json` 的输出用，也被日志与单测用；把它留在
// Windows 实现里，纯逻辑库（MinGW 单测只链 core）就看不到它，症状是链接期缺符号——
// 而它本身一行 OS 调用都没有，本来就不该被平台层绑住。

#include "nycdesk/unlock/service_state.hpp"

namespace nycdesk {
namespace unlock {

const char* ServiceStateName(ServiceState state) noexcept {
  switch (state) {
    case ServiceState::Running:
      return "running";
    case ServiceState::Stopped:
      return "stopped";
    case ServiceState::StartPending:
      return "start_pending";
    case ServiceState::StopPending:
      return "stop_pending";
    case ServiceState::NotInstalled:
      return "not_installed";
    case ServiceState::AccessDenied:
      return "access_denied";
    case ServiceState::Unknown:
      return "unknown";
  }
  return "unknown";
}

}  // namespace unlock
}  // namespace nycdesk
