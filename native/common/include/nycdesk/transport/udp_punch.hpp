// UDP 打洞（ICE-lite 风格）：两端经信令交换端点后互相发探测，成功则交出一条可靠字节流。
//
// 为什么需要这一层而不是"两边各发一个包"：NAPT 的三种行为让"往对端观测地址发一个包"
// 在多数真实网络里不成立 —— 需要**多轮、短间隔、多个目标**，并且要能处理两种不对称：
//   * 一端锥型、一端对称型：锥型那端会先收到一个来自"没见过的地址"的探测（peer-reflexive），
//     必须把它加进目标并在上面回 ack，否则对称那一端永远等不到回包；
//   * 两端都对称型：对端看到的公网端口与它发包时用的映射必然不同 —— 打洞概率为零。
//     这种情况**直接判死**（reason 写清楚），不要白打 3 秒再报超时。
//
// 探测报文（16 字节，与 udp_stream.hpp 同一口径：传输层分帧不占 schema 的消息 id）：
//   'N''Y''C''P' | version(1) | kind(1) | token(2) | ticket(8)
// token：probe 带本轮序号，ack **原样回带** —— 一来一往就是一条真实的 RTT 样本。
// （NYCD-147 里这两个字节是 reserved；现在用它，是因为可靠流的初始 RTO 必须由实测 RTT 推。）
// kind：1 = probe（我要打进你），2 = ack（我收到了，并且这个地址对我可达）。
//
// 「双向成立」是**按地址**判的，而且只认**同一个地址**上的两向证据（COL-243）：
// 该地址发过探测给我们（它进得来），我们打给它的探测也被它 ack 过至少 kAcksForPunched 条
// （我们出得去，且不是一条孤包）。不能用两个全局布尔 —— 那会把「探测来自 A、ack 来自 B」
// 拼成一次成功，而交出去的对端地址是 A，于是后面一整段字节都发往一个从没回过我们的地址
// （现场：打洞宣布成功，同一通道上的会话 TLS 10 秒收不到一条记录）。

#ifndef NYCDESK_TRANSPORT_UDP_PUNCH_HPP_
#define NYCDESK_TRANSPORT_UDP_PUNCH_HPP_

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/transport/stun.hpp"
#include "nycdesk/transport/udp_socket.hpp"
#include "nycdesk/transport/udp_stream.hpp"

namespace nycdesk {
namespace transport {

// 16 字节探测头的**唯一编码器**（Kotlin 侧要逐字节一致，见 udp_stream 同名函数的注释）。
//   'N''Y''C''P' | version(1) | kind(1) | token(2) | ticket(8)，小端序；kind：1=probe，2=ack。
inline constexpr std::size_t kPunchDatagramBytes = 16;
inline constexpr std::uint8_t kPunchKindProbe = 1;
inline constexpr std::uint8_t kPunchKindAck = 2;
// 判定"打得通"需要的 ack 条数（同一个地址）。1 条只证明**一个数据报**过了 NAT：
// 对端换映射之后残留的旧 ack、或一个正在消失的映射，都能给出唯一那一条。2 条意味着
// 至少两轮（路程 150ms）双向都成立。代价上限是一轮探测间隔（150ms），远小于预算。
inline constexpr std::uint32_t kAcksForPunched = 2;
void EncodePunchDatagram(std::uint8_t kind, std::uint16_t token, std::uint64_t ticket,
                         std::uint8_t out[kPunchDatagramBytes]);

// 对端参与打洞的全部事实（来自 signaling.punch_offer(113) 的 PunchEndpoint）。
//
// observed 是 STUN 给的公网映射，local 是对端自报的本机端口（同网段/同机时直达）。
// 两个都试是刻意的：家宽里"两台机器在同一个 NAT 后面"时，只有 local 那条路能通，
// 而它们互相的 observed 是同一个公网 IP 的不同端口（打过去会绕回 NAT 再被丢）。
struct PunchPeer {
  UdpAddress observed;
  UdpAddress local;
  bool supports{false};
  protocol::NatMapping mapping{protocol::NatMapping::Unknown};
};

struct PunchConfig {
  // 打洞总预算。3 秒是任务书的硬要求：超过它就必须回退，不许静默死等。
  std::uint32_t timeout_ms{3000};
  // 探测间隔。150ms → 20 轮，够穿过"两端发包时刻相位不同"的窗口；
  // 再短会把自己的 NAT 打出限速，再长则第一轮丢包就吃掉大半预算。
  std::uint32_t probe_interval_ms{150};
  // 一次发包最多打几个目标（observed + local + 学到的 peer-reflexive）。
  std::size_t max_targets{4};
  // 本端 NAT 的映射行为（由 ProbeReflexiveAddress 用 STUN 测出来）。
  protocol::NatMapping local_mapping{protocol::NatMapping::Unknown};
};

enum class PunchState : std::uint8_t {
  kProbing = 0,
  kPunched = 1,
  kFailed = 2,
};

enum class PunchFailure : std::uint8_t {
  kNone = 0,
  kPeerUnsupported = 1,  // 对端明说自己不支持 UDP 打洞
  kNoPeerAddress = 2,    // 对端既没有 srflx 也没有本机端口（没探测过）
  kSymmetricToSymmetric = 3,  // 两端都是端口相关型 NAT：判死，直接走中继
  kTimeout = 4,          // 预算用尽仍未双向互通
};

// 人读原因（日志与界面都用这一句；不许把失败静默成"连接超时"）。
const char* PunchFailureText(PunchFailure failure) noexcept;

struct PunchStats {
  std::uint32_t probes_sent{0};
  std::uint32_t probes_received{0};
  std::uint32_t acks_sent{0};
  std::uint32_t acks_received{0};
  std::uint32_t peer_reflexive_targets{0};
  std::uint32_t datagrams_dropped{0};
  // 打洞阶段量到的**对端 RTT**（EWMA，毫秒；0 = 一条样本都没有）。
  // 它是可靠流初始 RTO 的唯一来源（`DeriveInitialRtoMs`），也是日志里 rtt= 那个数。
  std::uint32_t rtt_ms{0};
  std::uint32_t rtt_samples{0};
};

// 打洞状态机（**非阻塞**：Step 推进一次，测试用 FakeClock 与用户态 NAT 替身确定性驱动）。
class UdpPuncher {
 public:
  virtual ~UdpPuncher() = default;

  // 推进一次。wait_ms > 0 时允许阻塞等待一条数据报（生产用收包切片，测试传 0）。
  virtual PunchState Step(std::uint32_t wait_ms) = 0;

  virtual PunchFailure failure() const = 0;
  // 失败原因（人读，含可复现的数字：几轮探测、打到哪几个地址、收到几条回包）。
  virtual std::string reason() const = 0;
  virtual PunchStats stats() const = 0;

  // 打洞成功后取走底层 socket 并建可靠通道（所有权转移，只能调用一次）。
  // 未打洞时返回 nullptr —— 调用方必须检查，不许"拿一个未打通的 socket 去握手"。
  virtual std::unique_ptr<UdpStreamSocket> TakeStream(const UdpStreamConfig& config) = 0;

  // 已经学到的对端地址（peer-reflexive 候选）；诊断用。
  virtual std::vector<UdpAddress> targets() const = 0;
};

std::unique_ptr<UdpPuncher> MakeUdpPuncher(std::unique_ptr<UdpSocket> socket, PunchPeer peer,
                                           std::uint64_t ticket, const PunchConfig& config, Clock& clock);

// 阻塞版：反复 Step 直到 Punched/Failed（生产调用点用它；测试用上面的状态机）。
// 返回最终状态；socket 的所有权始终在 puncher 里，成功后 TakeStream 取走。
// max_steps 是防守上限（缺省 4096 步 ≈ 82 秒真实等待），超时判定仍由状态机按 clock 做。
//
// cancel（可空）是**中止**信号，不是超时：置位后本函数立刻返回（通常是 kProbing，
// 表示这一局没打完），socket 仍归 puncher。它存在的理由是被控端同时跑着中继那条腿 ——
// 中继先成时打洞的结果已经没人要，而这条线程必须能 join（NYCD-170）。检查粒度是
// 一次 Step 的收包切片（≤20 ms），所以调用方拿到控制权的延迟有上界。
PunchState RunPunch(UdpPuncher* puncher, Clock& clock, std::uint32_t max_steps = 4096,
                    const std::atomic<bool>* cancel = nullptr);

// ---- STUN：本端映射与映射行为 ----
//
// 一次探测要发两条 Binding Request：先问 stun_server，再问"另一个目标"（服务端给的
// OTHER-ADDRESS，没有就用同一 IP 的 port+1）。两次的公网端口相同 → 映射与目标端口无关
// （锥型，可打）；不同 → 端口相关型（对称型）。只用一个 IP 无法区分"按 IP 相关"与
// "端点无关"，两者在打洞可行性上相同，所以统一报 EndpointIndependent 并在报告里写明。
//
// cancel（可空）与 RunPunch 的同名参数同一语义：置位即返回（ok=false，detail 写"已取消"）。
// 两次探测之间也查一次 —— 一个候选 500~800 ms，串 3 个候选就是两秒多，那段时间不该
// 占住一个已经没人要的打洞线程。
struct MappingProbe {
  bool ok{false};
  UdpAddress mapped;                                       // srflx（公网映射）
  protocol::NatMapping mapping{protocol::NatMapping::Unknown};
  std::string detail;                                      // 失败原因 / 诊断数字
};

MappingProbe ProbeReflexiveAddress(UdpSocket& socket, const UdpAddress& stun_server,
                                   std::uint32_t timeout_ms, Clock& clock,
                                   const std::atomic<bool>* cancel = nullptr);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_UDP_PUNCH_HPP_
