// 信令下发的中继授权（signaling.relay 105）→ 中继接入参数。
//
// 为什么单独成函数而不是在 host/client 两个薄壳里各写一遍：
//  1. 「一张可用的授权必须有哪几个字段」是**契约**，不是两处 UI 的私事。两处各写一份，
//     迟早变成"宿主校验了 token、客户端忘了校验 addr"这种半边成立；
//  2. 两个薄壳里逐字段拷贝 + 长度保护的那段约 40 行，复制门禁也会正当判红。
//
// 纪律：**本函数不打印票据**。票据是一次性凭据，写进日志等于把"再连一次"的能力留在磁盘上；
// 调用方要留证的只有 role/session/addr/port/expires_at_ms。

#ifndef NYCDESK_SESSION_RELAY_GRANT_HPP_
#define NYCDESK_SESSION_RELAY_GRANT_HPP_

#include <string>

#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/transport/relay.hpp"

namespace nycdesk {
namespace session {

// 校验并填充。local_role 是本端角色（"host" / "viewer"）—— 授权里不带角色，角色由
// 中继从票据里读，这里只是让本端知道自己该占哪个位。
// 失败时 out 不被改动，error（非空）给出缺了哪个字段（不含票据内容）。
Status ApplyRelayGrant(const protocol::SignalingRelay& grant, transport::RelayEndpoint* out,
                       const char* local_role, std::string* error);

// 校验 + 填充 + 留证（一行 `relay_grant role=…` 与结构化事件 relay.grant）。
//
// 留证与校验放一起，是因为"哪些字段可以进日志"和"哪些字段算授权齐全"是同一个契约：
// 分开写就会出现"日志里打了 addr 而校验没管 addr"这种半边。
// 票据永远不进日志 —— 它是一次性凭据，落盘等于把"再连一次"的能力留在磁盘上。
Status ApplyAndLogRelayGrant(const protocol::SignalingRelay& grant, transport::RelayEndpoint* out,
                             const char* local_role, std::string* error);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_RELAY_GRANT_HPP_
