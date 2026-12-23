// 会话 TLS 跑在 UDP 上的那一层：把「不可靠、会乱序、会重」的数据报变成**有序字节流**的 Socket。
//
// 为什么必须是 Socket（而不是"另起一个 UDP 会话通道"）：会话层的整套东西 —— TLS 1.3、
// SPKI pin、防重放、SRP —— 全部建立在 `Socket` 这个契约上（见 transport/net.hpp）。
// 把它实现成 Socket，`DialSessionOver` / `AcceptSession` 一行都不用改，pin 校验与握手
// 一字不动地跑在这条新通道上；换成"另写一套会话通道"，等于给 pin 校验再造一个漏检点。
//
// 只有三件事是本层独有的：
//   1. **分片**：一条 1 KiB 的 TLS 记录会被切成若干 ≤ mtu-20 的片，每片带 32 位序号；
//   2. **确认**：累计确认 + 32 位 SACK 位图，所以丢中间一片不会逼对端重发后面全部；
//   3. **重传与退避**：RTO 指数退避（超时把窗口降到 1 片、阈值减半，TCP Reno 同口径），
//      三个重复确认触发快速重传。没有这三条时，5% 丢包就足以让握手永远卡在同一片
//      （见 reports/NYCD-147.md 的红实验：会话卡在第 0 片、一个字节都推进不了）。
//
// 数据报格式（20 字节头 + ≤ mtu-20 字节载荷，**大端序** —— 由 be_wire.hpp 那一份
// WriteU32/WriteU64 决定；头注释曾写"小端序"，NYCD-158 的跨语言金标用例把它逮了出来）：
//   u64 ticket    打洞票据：用来把本次会话与端口上的杂包/上一次会话的残留分开；
//   u32 seq       本端发送序号（从 0 起，每片 +1，**重传沿用原序号**）；
//   u32 ack       期望的对端下一个序号（累计确认）；
//   u32 ack_bits  对 [ack, ack+31] 的位图，bit0 = ack+1 已收到（TCP SACK 的同一口径）。
//
// 为什么把 ticket 放进每个头而不是只握手一次：UDP 端口没有连接状态，上一次会话迟到的
// 重传会在新会话里被当成合法序号 —— 那是"票据复用"的直接危害，这一位是唯一的挡板。

#ifndef NYCDESK_TRANSPORT_UDP_STREAM_HPP_
#define NYCDESK_TRANSPORT_UDP_STREAM_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/udp_socket.hpp"

namespace nycdesk {
namespace transport {

// 数据报头固定 20 字节（见文件头）。MTU 取 1200 而不是 1500 的理由：
// 公网路径上常见 1492（PPPoE）、1280（IPv6 隧道下限），丢一个分片就要重传一次，
// 而 1180 字节的载荷已经能把 1 KiB 的 TLS 记录一片装下。
inline constexpr std::size_t kUdpStreamHeaderBytes = 20;
inline constexpr std::uint16_t kUdpStreamMtu = 1200;

// 初值 RTO 的地板与天花板（NYCD-158）。
//
// 为什么不能再用一个固定 200ms：那是按"跨城 RTT 60~120ms"定的。用户现场单向 >200ms 时，
// RTO < RTT 意味着**每一片都被当成丢包**——重传放大拥塞、窗口退到 1，首帧就会被自己拖死。
// 反过来把定值放大到 1s，局域网里一次真丢包要等 1s 才重传，同样是把首帧拖死。
// 唯一正确的来源是**这条路径自己量到的 RTT**（打洞阶段已经有现成的样本）。
inline constexpr std::uint32_t kUdpStreamRtoFloorMs = 150;
inline constexpr std::uint32_t kUdpStreamRtoCapMs = 2000;

// 由实测 RTT 推初值 RTO：2×RTT（RTT 里已经含了往返两段，再乘 2 是给抖动留余量），
// 夹在 [150ms, 2s]。rtt_ms = 0 表示没量到（STUN/打洞都没成功拿到样本）→ 用地板。
inline std::uint32_t DeriveInitialRtoMs(std::uint32_t rtt_ms) {
  if (rtt_ms == 0) {
    return kUdpStreamRtoFloorMs;
  }
  const std::uint64_t doubled = static_cast<std::uint64_t>(rtt_ms) * 2u;
  if (doubled < kUdpStreamRtoFloorMs) {
    return kUdpStreamRtoFloorMs;
  }
  if (doubled > kUdpStreamRtoCapMs) {
    return kUdpStreamRtoCapMs;
  }
  return static_cast<std::uint32_t>(doubled);
}

struct UdpStreamConfig {
  std::uint16_t mtu{kUdpStreamMtu};
  // 初始重传超时。**不要手填一个定值**：打洞成功后由 MeasuredRtt 推（见 DeriveInitialRtoMs），
  // 没有样本时会落到地板 150ms。留 200 只是给"不经打洞直接建流"的调用方一个保守缺省。
  std::uint32_t rto_ms{200};
  std::uint32_t max_rto_ms{3000};
  // 单次阻塞等待的上限。它决定 TLS 在 UDP 上的响应延迟（对端刚发的记录最多晚这么多才被处理），
  // 也是「打洞状态机/Tick 循环」能拿回控制权的粒度。
  std::uint32_t recv_poll_slice_ms{20};
  // 乱序缓冲上限（片）。超了就地丢弃更靠后的片 → 对端按 SACK 重传。
  // 丢包率越高、带宽越大，需要的窗口越大；96 片 ≈ 110 KiB 在路上。
  std::size_t rx_window_segments{96};
  // 出站字节缓冲上限：SendSome 写满之后只收下能收的部分（*sent 可能小于 data.size），
  // 剩下的由调用方下一拍从 data.data + *sent 继续（**不是**无限增长）。
  // 1 MiB ≈ 单条最大协议消息，够 TLS 一次会话主密钥交换，也够一次视频关键帧。
  std::size_t tx_buffer_limit_bytes{1u << 20};
};

// 观测项（日志与"卡在哪一片"的诊断用）。
struct UdpStreamStats {
  std::uint64_t segments_sent{0};
  std::uint64_t segments_retransmitted{0};
  std::uint64_t segments_received{0};
  std::uint64_t duplicates_dropped{0};
  std::uint64_t out_of_order_buffered{0};
  std::uint64_t foreign_datagrams{0};
  // 本流替打洞层回掉的探测包条数（见 udp_punch_wire.hpp 的文件头）：先成的一端靠它
  // 继续帮对端凑满 ack。非 0 说明"对端还在打洞时我们已经在这条流上了"这件事真的发生了。
  std::uint64_t punch_probes_answered{0};
  std::uint64_t bytes_sent{0};
  std::uint64_t bytes_received{0};
  std::uint64_t rto_fires{0};
  std::uint64_t fast_retransmits{0};
  std::uint32_t cwnd_segments{0};
  std::uint32_t rto_current_ms{0};
  std::uint32_t rx_waiting_for{0};
  std::uint32_t tx_unacked{0};
};

// 这条通道是 SessionTls 唯一认识的形状（Socket）。stats() 是额外能力，测试与日志用它，
// 会话层不需要知道。
class UdpStreamSocket : public Socket {
 public:
  virtual UdpStreamStats stats() const = 0;
  // 只推进收发（收包/确认/重传），**不交付字节**：已收到的载荷留在流内部，下一次 Recv 取。
  // 用途是会话层在把这条流交给 TLS 之前的"对端到底在不在说话"判据（COL-243）：
  // 打洞成功只证明探测一来一往过了，首片字节才证明**这条流**通。
  virtual void PumpFirstBytes(std::uint32_t wait_ms) = 0;
  // 当前对端端点（打洞阶段可能从"服务器给的观测地址"换成"对端实际发包的地址"）。
  virtual UdpAddress peer() const = 0;
};

// 20 字节头的**唯一编码器**（NYCD-158：Kotlin 侧要逐字节一致，所以这里必须是被实现自己
// 调用的那一份，而不是测试另写一遍）。
//   u64 ticket | u32 seq | u32 ack | u32 ack_bits，大端序（与 be_wire.hpp 同一口径）。
void EncodeUdpStreamHeader(std::uint64_t ticket, std::uint32_t seq, std::uint32_t ack,
                           std::uint32_t ack_bits, std::uint8_t out[kUdpStreamHeaderBytes]);

// 建一条可靠通道。socket 的所有权转移进来；peer 是首包的目的地址。
//
// ticket 必须两端一致（由主控端生成、被控端从 offer 里回填），否则每一片都会被丢。
// clock 必须比返回的流**活得久**：流只保存引用，之后的重传/超时全按它算。壳里把
// 局部 SteadyClock 传进来，回调一返回流就在读已析构对象（NYCD-166：会话刚建立就 AV）。
std::unique_ptr<UdpStreamSocket> MakeUdpStreamSocket(std::unique_ptr<UdpSocket> socket,
                                                     const UdpAddress& peer, std::uint64_t ticket,
                                                     const UdpStreamConfig& config, Clock& clock);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_UDP_STREAM_HPP_
