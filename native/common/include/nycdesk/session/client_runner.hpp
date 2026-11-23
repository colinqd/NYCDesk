// Client 侧会话运行器（P1-3）：拨号 → 发 N 条 Input → 收回声 → 校验顺序与不丢。
//
// 为什么"发完就走"不算验收：那只能证明写进内核成功。P1-3 要证的是**对端真的解出来了**，
// 所以每条都要等回声、比对 seq，并按 seq 记 RTT —— 丢一条、乱一条，统计里立刻露出来。

#ifndef NYCDESK_SESSION_CLIENT_RUNNER_HPP_
#define NYCDESK_SESSION_CLIENT_RUNNER_HPP_

#include <cstdint>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/socket.hpp"

namespace nycdesk {
namespace session {

struct ClientConfig {
  transport::Endpoint endpoint{};
  transport::ChannelConfig channel;
  std::uint32_t count{1};        // 发多少条并等回声
  std::uint32_t timeout_ms{15000};  // 整轮超时（不是单条）
  bool print_state{false};
  // 反证模式：发一条 **max_message_bytes + 1** 的消息，断言被本地拒收（InvalidArgument）。
  // 用来证明"上限真的生效"，而不是"上限写在头文件里没人用"。
  bool oversize_probe{false};
};

// 返回 Ok = N 条全部按序收回；Timeout = 整轮超时；其余为致命错误。
Status RunClient(const ClientConfig& config);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_CLIENT_RUNNER_HPP_
