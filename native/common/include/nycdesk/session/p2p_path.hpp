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

#include <atomic>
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
  // 中止信号（可空）。置位 = 这一局已经没人要（另一条腿先成），本函数立刻收手。
  // 为什么放在请求里而不是 RunHost 自己判断：真正在等的是 transport 的探测循环，
  // 只有它能按 20 ms 粒度看见这个信号。放在外面只能等整个预算跑完。
  const std::atomic<bool>* cancel{nullptr};
};

enum class PathFailure : std::uint8_t {
  kNone = 0,
  kSocketUnavailable = 1,  // 本端开不出 UDP socket（平台不支持 / 端口被占）
  kPunchFailed = 2,        // 打洞失败（原因见 reason，含 PunchFailure）
};

struct UdpPathResult {
  bool punched{false};
  // 被 cancel 叫停。它与 punched/失败是第三件事：既没打通，也没"失败"——
  // 把主动放手写成 udp_failed 会让每一条走中继的会话都留下一条看起来像网络故障的日志。
  bool cancelled{false};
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

// 下一级是谁。两端、两条路径、每一个失败原因都以这一句结尾 —— 它是"打洞失败 ≠ 会话失败"
// 在文案上的唯一落点，所以只能有一份（NYCD-158：以前 wiring 与 p2p_path 各写一遍）。
inline constexpr const char* kNextLevelSuffix = " → 走下一级（中继/直连）";

// 打在日志回调上的一行。极薄，但两个 TU 都要用，所以放头文件（inline）。
inline void EmitPathLog(const std::function<void(std::string_view)>& log, const std::string& line) {
  if (log) {
    log(line);
  }
}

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

// 在打洞出来的通道上接受会话（被控端侧）。与上面那条同一条纪律：TlsServerIdentity 与
// 服务端 pin 判定全部由 session_tls 的 AcceptSession 决定，本层不出现任何 TLS 细节。
// 两侧对称地各有一个入口，是为了让「UDP 路径也用同一套 pin 校验」在两端都是**结构事实**
// —— 只有客户端那一侧固定住，被控端仍然可能被写成"另起一条 Accept"。
Status AcceptSessionOverPunchedUdp(std::unique_ptr<transport::Socket> stream,
                                   transport::TlsServerIdentity* identity,
                                   std::uint32_t handshake_timeout_ms,
                                   std::unique_ptr<transport::Socket>* out,
                                   transport::SessionTlsInfo* info = nullptr);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_P2P_PATH_HPP_
