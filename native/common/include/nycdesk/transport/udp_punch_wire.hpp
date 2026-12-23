// 打洞探测包的**线上格式**（16 字节）与它的编解码：打洞状态机与可靠流两个 TU 都读它。
//
// 为什么单独一个头（NYCD-250）：先判定"打通"的那一端**立刻把 socket 交给可靠流**
// （`UdpPuncher::TakeStream`），而另一端还差一条 ack 才能宣布成功（kAcksForPunched）。
// 它此后发出的探测只会落到那条流上；流若把 16 字节的探测当"外来包"丢掉，对端就永远凑不满，
// 表现是「本端已打通、对端打洞超时」——
// CI 原文：`p2p_path=udp_failed … 收到 2 个探测 / 1 个 ack`（NYCD-250）。
// 所以可靠流必须能**认出**并回答自己票据的探测包，而认得出的前提是格式只有一份定义。
//
// 探测报文（与 udp_stream.hpp 同一口径：传输层分帧不占 schema 的消息 id）：
//   'N''Y''C''P' | version(1) | kind(1) | token(2) | ticket(8)，大端序（与 be_wire.hpp 同一口径）
//   kind：1 = probe（我要打进你），2 = ack（我收到了，并且这个地址对我可达）
//   token：probe 带本轮序号，ack **原样回带**（一来一往就是一条真实 RTT 样本）

#ifndef NYCDESK_TRANSPORT_UDP_PUNCH_WIRE_HPP_
#define NYCDESK_TRANSPORT_UDP_PUNCH_WIRE_HPP_

#include <cstddef>
#include <cstdint>

namespace nycdesk {
namespace transport {

inline constexpr std::size_t kPunchDatagramBytes = 16;
inline constexpr std::uint8_t kPunchVersion = 1;
inline constexpr std::uint8_t kPunchKindProbe = 1;
inline constexpr std::uint8_t kPunchKindAck = 2;

// 16 字节探测头的**唯一编码器**（Kotlin 侧要逐字节一致，见 udp_stream 同名函数的注释）。
void EncodePunchDatagram(std::uint8_t kind, std::uint16_t token, std::uint64_t ticket,
                         std::uint8_t out[kPunchDatagramBytes]);

// 一条解析出来的探测报文。
struct PunchDatagram {
  std::uint8_t kind{0};
  std::uint16_t token{0};
  std::uint64_t ticket{0};
};

// 解析失败（长度、魔数、版本任一不对）返回 false：调用方一律丢弃，不猜。
bool DecodePunchDatagram(const std::uint8_t* data, std::size_t size, PunchDatagram* out);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_UDP_PUNCH_WIRE_HPP_
