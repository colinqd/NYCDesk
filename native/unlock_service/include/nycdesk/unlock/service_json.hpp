// 服务状态的单行 JSON（ctl 的 `status --json` / `service on|off --json` 用）。
//
// 为什么要单独一个可测的纯函数，而不是在 ctl_main 里 printf：
// 这里出过一次真实缺陷 —— 停止服务后 `service` 字段仍写 "running"，而同一个对象里的
// `running` 已经是 false。客户端读哪个字段都能拿到答案，于是「服务到底开没开」取决于
// 它对着一份自相矛盾的 JSON 挑了哪个键。**两个字段表达同一件事时，绝不能各有各的算法**：
// 这里 `service` 直接由 `running` 派生，唯一来源是 SCM 报的状态。

#ifndef NYCDESK_UNLOCK_SERVICE_JSON_HPP_
#define NYCDESK_UNLOCK_SERVICE_JSON_HPP_

#include <string>

#include "nycdesk/unlock/service_state.hpp"

namespace nycdesk {
namespace unlock {

// 单行 JSON：{"service":"running|stopped|...","running":bool,"available":bool,"reason":"..."}
//   * service  —— **始终等于** ServiceStateName(state)，因此 "running" ⟺ running==true；
//   * running  —— SCM 真值；
//   * available —— 服务在跑**且**有交互会话（调用方算好传进来）。
// reason 按不可信输入转义：它是我们自己写的文案，但会经过对端管道，不该有例外。
std::string ServiceStatusJson(ServiceState state, bool available, const std::string& reason);

// JSON 字符串值转义（引号、反斜杠、控制字符）。
std::string JsonEscape(const std::string& text);

}  // namespace unlock
}  // namespace nycdesk

#endif  // NYCDESK_UNLOCK_SERVICE_JSON_HPP_
