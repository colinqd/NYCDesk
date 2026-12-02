// NYCDesk CI 违规夹具：生产代码里静默关掉会话认证（本文件不参与构建）。
// 用途：python tools/ci/runall.py --selftest / auth_gate.py --selftest 必须打印 DETECTED。
// 命中形态：config.allow_unauthenticated = true —— 没有配对码、也没有白名单理由的那种写法。

#include "nycdesk/session/host_runner.hpp"

namespace nycdesk::session {

// 这就是 2026-12-01 之前宿主里的默认行为：不给码 = 不认证，日志里什么都看不出来。
// 它看起来"只是没配码的兜底"，实际让广播/演示现场之外的每一次会话都可能是无身份的。
void ConfigureImplicitlyUnauthenticated(HostConfig& config) {
  config.allow_unauthenticated = true;
}

}  // namespace nycdesk::session
