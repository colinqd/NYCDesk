// 会话路径选择：UDP 打洞这一级的唯一入口（打洞结果 → 可靠通道 → 会话 TLS）。
//
// 为什么要有这一层（而不是让壳直接调打洞器）：任务书里最贵的一条纪律是
// **"打洞失败不许静默成直连超时"**。把「打洞 → 失败原因 → 回退」收成一个返回结构，
// 动作才只有一处可写错：调用方拿到 `fallback_required=true` 就必须走下一级，
// 而 `reason` 是给用户和日志看的那一句（不是给代码判类别的）。
//
// 竞速顺序（第二段做统一竞速时按这个顺序量化，第一段只有 UDP 这一级有实现）：
//   LAN TCP → WAN TCP（NYCD-146 的端口映射）→ **UDP 打洞（本文件）** → 中继（NYCD-145）
// 总预算 ≤ 6 秒：UDP 这一级占 3 秒（PunchConfig::timeout_ms），其余各级各自有预算。

#ifndef NYCDESK_SESSION_P2P_PATH_HPP_
#define NYCDESK_SESSION_P2P_PATH_HPP_

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/session_tls.hpp"
#include "nycdesk/transport/udp_punch.hpp"
#include "nycdesk/transport/udp_stream.hpp"

namespace nycdesk {
namespace session {

// 打洞这一级的输入。socket 必须**已经**绑定并做过 STUN 探测（否则 observed 为空，
// 打洞会以"对端没有可用地址"失败——那是对的，但更该在更早的地方被发现）。
struct UdpPathRequest {
  std::unique_ptr<transport::UdpSocket> socket;
  transport::PunchPeer peer;
  std::uint64_t ticket{0};
  transport::PunchConfig punch;
  transport::UdpStreamConfig stream;
};

enum class PathFailure : std::uint8_t {
  kNone = 0,
  kSocketUnavailable = 1,  // 本端开不出 UDP socket（平台不支持 / 端口被占）
  kPunchFailed = 2,        // 打洞失败（原因见 reason，含 PunchFailure）
};

struct UdpPathResult {
  bool punched{false};
  PathFailure failure{PathFailure::kNone};
  transport::PunchFailure punch_failure{transport::PunchFailure::kNone};
  // 人读原因。成功时是 "udp_punched peer=… rtt…"；失败时是打洞原因 + 「→ 走下一级」。
  // 这一句就是日志里/界面上要出现的那行，不许被替换成 "连接超时"。
  std::string reason;
  // 打洞失败时必须走回退路径（中继/直连）。调用方**不允许**忽略这一位。
  bool fallback_required{false};
  transport::PunchStats stats;
  std::unique_ptr<transport::UdpStreamSocket> stream;  // punched 时非空
};

// 跑这一级：打洞（预算 3 秒）→ 成功则交出可靠通道，失败则填 reason 并置 fallback_required。
// log 收到的行带 `p2p_path=udp_*` 前缀，便于脚本与真机排障按前缀抓。
UdpPathResult OpenUdpPath(UdpPathRequest request, Clock& clock,
                          const std::function<void(std::string_view)>& log = nullptr);

// 在打洞出来的通道上跑会话 TLS（客户端侧）。
//
// 这里只是把 `DialSessionOver` 的入参类型固定成"打洞出来的通道"，好让"这条路径也用同一套
// pin 校验"成为结构事实而不是口头约定：实现里没有任何 TLS 细节，pin/版本/防重放全部由
// session_tls 那一份代码决定（与 TCP 路径逐字节相同）。
// stream 的所有权转移进来（成功失败都由本层释放）；*out 在 Ok 时由调用方接管。
Status DialSessionOverPunchedUdp(std::unique_ptr<transport::Socket> stream,
                                 const transport::SessionTlsConfig& tls,
                                 std::uint32_t handshake_timeout_ms, transport::Socket** out,
                                 transport::SessionTlsInfo* info = nullptr);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_P2P_PATH_HPP_
