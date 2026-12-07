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

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/link_info.hpp"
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
  // STUN 候选链（NYCD-158）：非空时逐项探测、首个成功即停；空则只试 stun_server。
  // 顺序由调用方决定（显式配置 → 信令主机:3478 → 内置兜底），本层只负责"换目标要留痕"。
  std::vector<transport::UdpAddress> stun_candidates;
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
  // **本端**要报给对端的内网地址（可选）。空 = 不报 local 候选（只剩 STUN 的 observed）。
  //
  // 为什么必须有这一项：UdpSocket 只知道自己绑在 0.0.0.0 上，本端真实的 LAN 地址它不知道。
  // 以前这里硬写 "0.0.0.0"，对端拿到这个目标后要么丢掉、要么打到自己身上 —— 同网段
  // （手机与 PC 同一 Wi-Fi）本来最该走的那条路因此从来没被用过，只能依赖 NAT hairpin
  // 的 observed 地址（NYCD-164）。值由壳探测（与 `lan_addr=` 同一份来源）。
  std::string self_local_host;
  // 中止信号（可空）。置位 = 这一局已经没人要（被控端上另一条腿先成），整条打洞链
  // 立刻收手：探测循环（20 ms 粒度）、STUN 收包、两次探测之间各查一次。
  // 为什么必须一路传到底：不传的话，`RunPunchSource` 返回之前还得把 3 秒预算跑完，
  // 而被控端为了 join 这条线程会把已经接上的会话一起等住（NYCD-170 的根因）。
  const std::atomic<bool>* cancel{nullptr};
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
  // 用的是哪个 STUN、前一个为什么被跳过（`stun=…(fallback#2 from=… reason=…)`）。
  std::string stun_line;
  transport::PunchStats stats;
  std::unique_ptr<transport::UdpStreamSocket> stream;  // kPunched 时非空
};

// 打洞结果 → 会话日志要的地址/RTT（`session_link=` 那一行的 local/remote/rtt_ms）。
//
// 为什么单独一个函数：宿主壳与"真会话"用例都拿到 PunchAttempt，两处各写一遍
// "STUN 映射优先、否则用自报的 local"就会出现两份口径 —— 而这两份口径差一次，
// 日志里的 local 就不再是"这条流实际用的地址"。未知字段留空，由 FormatSessionLink 写 unknown。
LinkFacts PunchLinkFacts(const PunchAttempt& attempt);

// 生产用的 UDP socket 工厂：绑 0.0.0.0、端口交给内核（NYCD-166 收进公共实现：
// 宿主与主控端曾经各写一份，两份只差一个变量名 —— dup 门禁里就是重复段）。
std::unique_ptr<transport::UdpSocket> OpenPunchSocket(std::uint16_t bind_port);

// 内置兜底 STUN（腾讯云，用户实测可用）。候选链**不许只靠配置文件**：配置文件写错、
// 或用户自建节点没开 3478/UDP，都会让整条打洞在上面白等两轮再失败。
constexpr const char* kFallbackStunHost = "100.27.204.28";

struct StunChainResult {
  transport::MappingProbe mapping;  // 命中那一项的结果；全失败时是最后一项的
  // 一行人读结论，格式与控制端面板一致：
  //   stun=100.27.204.28:3478(fallback#2 from=119.166.153.113:3478 reason=unreachable)
  //   stun=none tried=a,b detail="<最后一项的 detail>"
  std::string line;
  std::size_t used_index{0};  // 命中第几个候选（1 起）；0 = 全失败
};

// 候选链：显式配置 → 信令主机:3478 → kFallbackStunHost:3478，去重保序、截到 max_candidates。
std::vector<transport::UdpAddress> BuildStunCandidates(
    const std::vector<transport::UdpAddress>& configured, std::string_view signaling_host,
    std::size_t max_candidates = 3);

// 沿候选逐个探测（每项 timeout_ms），首个 ok 即停；全失败时 line 带最后一项的 detail ——
// "都不通"对用户没用，他要看的是最后那个地址为什么不通。
StunChainResult ProbeStunChain(transport::UdpSocket& socket,
                               const std::vector<transport::UdpAddress>& candidates,
                               std::uint32_t timeout_ms, Clock& clock,
                               const std::atomic<bool>* cancel = nullptr);

// p2p_path= 行的标准出口（宿主与主控端共用）：stdout + 立即 flush。
void StdoutPunchLog(std::string_view line);

// 「跑一次本端打洞并交出会话通道」的壳侧唯一实现（NYCD-166）：两个壳各写一份的结果是
// 一处改了顺序、另一处没改，而且 dup 门禁里它们是同一段。out 在 Ok 时接管流，
// reason 在失败时带人读原因（已由 p2p_path= 行打过），facts 是会话日志要的地址/RTT。
// on_punched 在流被交出**之前**调用（宿主用它打 `p2p=punched role=host …` 那一行）。
using PunchObserver = std::function<void(const PunchAttempt&)>;
Status RunPunchSource(PunchRole role, PunchExchange& exchange, const PunchWiringConfig& punch,
                      Clock& clock, std::unique_ptr<transport::Socket>* out, std::string* reason,
                      LinkFacts* facts, const PunchObserver& on_punched = nullptr);

// 跑完这一级。日志行统一带 `p2p_path=` 前缀（成功 `udp_punched`，失败 `udp_failed`），
// 成功时随行带上实际路径，便于真机按前缀抓一次会话走了哪条路。
// clock 必须活到 attempt.stream 结束（可靠流持有它的引用）：壳里用局部 SteadyClock
// 会在回调返回后让流的每一个 NowMs() 读到已析构对象（NYCD-166 本机实测 AV）。
PunchAttempt RunPunchExchange(PunchRole role, PunchExchange& exchange,
                              const PunchWiringConfig& config, Clock& clock,
                              const std::function<void(std::string_view)>& log = nullptr);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_P2P_WIRING_HPP_
