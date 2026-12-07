// 主控端壳的「打洞回调」唯一构造点（NYCD-166）。
//
// 158 §8.4 的遗留是「`ClientConfig::udp_punch` 早就在，壳里那 30 行没写」：端点交换、
// 开 socket、跑打洞、失败带 reason 交回 —— 这些在 host 壳里已经有一份，在 client 壳里
// 再从零写一遍，两边对"什么算失败"的理解就会分叉（p2p_wiring.hpp 开头那条纪律）。
// 所以客户端这半只写一次，放在信令层（它天然依赖 signaling::Client，而 session 层不）。
//
// 时钟由调用方持有：打洞成功后的可靠流会一直读它（见 udp_stream.hpp 的注释）。

#ifndef NYCDESK_SIGNALING_PUNCH_SOURCE_HPP_
#define NYCDESK_SIGNALING_PUNCH_SOURCE_HPP_

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/session/link_info.hpp"
#include "nycdesk/session/p2p_wiring.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/udp_socket.hpp"

namespace nycdesk {
namespace signaling {

class Client;

struct ClientPunchOptions {
  std::string session_id;
  // 主控端生成的打洞票据；被控端从 offer 里回填，两端必须一致。
  std::uint64_t ticket{0};
  // 本端内网 IPv4（空 = 不报 local 候选，只用 STUN 的 observed）。
  std::string self_local_host;
  std::vector<transport::UdpAddress> stun_candidates;
  std::uint32_t punch_timeout_ms{3000};
};

// 与 session::UdpPunchSource 同形（ClientConfig::udp_punch 的契约）；
// 第一个参数是中止信号（见 host_runner.hpp 的 UdpPunchSource 注释）。
using PunchCallback = std::function<Status(const std::atomic<bool>*, std::unique_ptr<transport::Socket>*,
                                          std::string*, session::LinkFacts*)>;

// 返回 `ClientConfig::udp_punch` 需要的回调；signaling 必须活到会话结束（它同时是
// punch_offer 转推的唯一读者）。空 std::function = 没有可用的信令连接（直连模式）。
PunchCallback MakeClientPunchSource(Client* signaling, const ClientPunchOptions& options,
                                    Clock& clock);

}  // namespace signaling
}  // namespace nycdesk

#endif  // NYCDESK_SIGNALING_PUNCH_SOURCE_HPP_
