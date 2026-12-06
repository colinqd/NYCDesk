// 把「已经写好的 UDP 打洞」接进会话：信令交换 → STUN → 打洞 → 交出会话通道。
//
// 为什么单独一层（而不是在 host_runner / client_runner 里各写一遍）：
// 两端要做的事**顺序不同但内容相同** —— 被控端先等对端的 punch_offer 再动，控制端主动
// 先提交自己的端点；剩下的（开 socket、问 STUN、填 PunchEndpoint、OpenUdpPath、失败带
// reason 回退）逐字一样。写两遍的代价不是重复代码，而是两端对"什么算失败"的理解会分叉：
// 一端把「对端还没 offer」当失败直接回退，另一端还在等 —— 症状是"打洞有时成功有时超时"，
// 而日志里看不出任何一边错过了。
//
// 为什么 IO 全部经注入（PunchExchange / open_socket）：这一段是本任务唯一的**判据**
// （打洞成功 → 走它；失败 → fallback_required + reason，不许静默成超时），
// 而判据必须能在假时钟 + 用户态 NAT 里被钉住，不依赖真信令服务。
//
// 纪律（抄自 p2p_path.hpp 开头，本文件同样适用）：打洞失败**永远**带着自己那一级的原因
// 和「下一级是谁」返回，调用方看到 `PunchOutcome::kFallback` 就必须换路 —— 不许把这一级
// 的失败改写成一条 TCP 拨号的超时。

#ifndef NYCDESK_SESSION_P2P_WIRING_HPP_
#define NYCDESK_SESSION_P2P_WIRING_HPP_

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/p2p_path.hpp"
#include "nycdesk/transport/udp_punch.hpp"
#include "nycdesk/transport/udp_socket.hpp"
#include "nycdesk/transport/udp_stream.hpp"

namespace nycdesk {
namespace session {

// ---- 端点 ↔ 协议结构：这一对是全仓库唯一的转换点 ----
//
// PunchEndpoint 在线上有 observed_addr / observed_port / local_addr / local_port（schema_rev 25），
// 而打洞状态机要的是两个完整的 UdpAddress。转换处是"两边字段名看起来一样、语义却不同"
// 的经典落点（local_port 是**对端**的本机端口、observed 是**对端**的公网映射），
// 所以只允许有一份实现，并且有往返用例钉住。

// 对端端点 → 打洞输入。端点自带 local_addr（schema_rev 25）时用它；没有（老对端）才用
// 调用方给的 peer_local_addr；两者都空 → local 留空（只打 observed）。
// 为什么这一支必须存在：家宽里"两台机器在同一个 NAT 后面"时，observed 是同一个公网 IP 的
// 不同端口，打过去会被 NAT 回环丢掉；只有对端自报的**内网地址**那条路能通。
transport::PunchPeer ToPunchPeer(const protocol::PunchEndpoint& endpoint,
                                 const char* peer_local_addr = nullptr);

// 本端端点。observed 无效（STUN 没通）时 observed_* 留空但 supports 仍为 true：
// 「我支持打洞，只是不知道自己的公网映射」与「我不支持」是两件事，
// 前者打洞可能失败（对端只能试 local），后者根本不该发探测。
protocol::PunchEndpoint MakePunchEndpoint(const transport::UdpAddress& local,
                                          const transport::UdpAddress& observed,
                                          protocol::NatMapping mapping, std::uint64_t ticket,
                                          bool supports);

// 信令侧：punch_offer(113) / punch_reply(114)。
//
// 全部非阻塞可超时（Timeout = 这一刻还没有，不是错误），因为两端都在别人的主循环里
// 被轮询：被控端要同时监听 TCP 并取中继票，控制端在会话建立前只有几秒预算。
class PunchExchange {
 public:
  virtual ~PunchExchange() = default;

  // 等**对端**的 punch_offer（服务器转推的那一条）。Timeout = 还没有。
  virtual Status WaitPeerOffer(protocol::SignalingPunchOffer* out, std::uint32_t timeout_ms) = 0;

  // 提交本端端点，拿回服务器手上现有的对端端点（matched=false = 对端还没 offer）。
  virtual Status SubmitSelf(const protocol::SignalingPunchOffer& self,
                            protocol::SignalingPunchReply* reply, std::uint32_t timeout_ms) = 0;
};

// 哪一端先动。被控端在别人的 accept 循环里被轮询，所以它必须"有人想打才动"，
// 否则每一拍都会开一个 socket、问一次 STUN，白烧 CPU 且会把自己的 NAT 映射顶掉。
enum class PunchRole : std::uint8_t {
  kHost = 0,    // 先等对端 offer
  kClient = 1,  // 主动提交自己的端点，然后在预算内等对端 offer / reply
};

struct PunchWiringConfig {
  std::string session_id;
  // 打洞票据：两端必须一致（由控制端生成、被控端从 offer 里回填），否则每一片都被丢。
  std::uint64_t ticket{0};
  // 空地址 = 没配 STUN：照样试打洞，只是 self.observed 为空（对端只能打 local）。
  transport::UdpAddress stun_server;
  std::uint32_t stun_timeout_ms{800};
  // 等对端 offer 的预算（只对 kHost 有意义；kClient 用 punch.timeout_ms 里的一部分）。
  std::uint32_t peer_wait_ms{3000};
  transport::PunchConfig punch;
  transport::UdpStreamConfig stream;
  // 开一个 UDP socket（已绑定）。生产 = OpenUdpSocket("0.0.0.0", bind_port)；测试 = 用户态 NAT。
  std::function<std::unique_ptr<transport::UdpSocket>(std::uint16_t bind_port)> open_socket;
  std::uint16_t bind_port{0};
  // 打洞这一级怎么跑：默认 = OpenUdpPath（阻塞，最多 punch.timeout_ms）。
  // 测试注入它的理由与 open_socket 同 —— 判据要求"两端同时推进"，而阻塞版一次只推进一端。
  std::function<UdpPathResult(UdpPathRequest, Clock&, const std::function<void(std::string_view)>&)>
      run_punch;
  // 对端自报的内网地址（可选，见 ToPunchPeer）。
  std::string peer_local_addr;
};

enum class PunchOutcome : std::uint8_t {
  kPunched = 0,   // stream 非空，交给会话 TLS
  kFallback = 1,  // 必须走下一级；reason 是给用户看的那一句
};

struct PunchAttempt {
  PunchOutcome outcome{PunchOutcome::kFallback};
  std::string reason;
  protocol::PunchEndpoint self;
  protocol::PunchEndpoint peer;
  transport::MappingProbe mapping;
  transport::PunchStats stats;
  std::unique_ptr<transport::UdpStreamSocket> stream;  // kPunched 时非空
};

// 跑完这一级。日志行统一带 `p2p_path=` 前缀（成功 `udp_punched`，失败 `udp_failed`），
// 成功时随行带上实际路径，便于真机按前缀抓一次会话走了哪条路。
PunchAttempt RunPunchExchange(PunchRole role, PunchExchange& exchange,
                              const PunchWiringConfig& config, Clock& clock,
                              const std::function<void(std::string_view)>& log = nullptr);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_P2P_WIRING_HPP_
