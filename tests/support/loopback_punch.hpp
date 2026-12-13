// 真回环 UDP 打洞的共用夹具：两端用同一份构造，只差 PunchRole。
//
// 为什么抽出来：p2p_host_link（MinGW，验交接与日志）与 p2p_tls（MSVC，验打洞腿的会话
// TLS）都要「真 socket + 真探测 + 两端都到齐才开打」。复制第二份正是 dup 门禁要挡的形状，
// 而且两份的口径一旦分叉，"打通"在两个用例里就不是一回事。
//
// 成功判据是**事件**而不是毫秒：两端都走到打洞阶段（PunchBarrier）才放行探测；
// punch_budget_ms 只在真卡死时打满，失败时调用方把实测耗时与它一起打印。这条纪律来自 COL-257。
// 窗口取 SessionBudget::punch_ms（默认预算下的 5s），不再是一个独立的 test guard：用例要
// 一段更长的窗口就改它自己那个 SessionBudget（NYCD-250）。
//
// 位置：只放夹具，不含产品逻辑；open_socket / run_punch 都是 p2p_wiring 的公开注入点。

#ifndef NYCDESK_TESTS_LOOPBACK_PUNCH_HPP_
#define NYCDESK_TESTS_LOOPBACK_PUNCH_HPP_

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/session/p2p_path.hpp"
#include "nycdesk/session/session_budget.hpp"
#include "nycdesk/session/p2p_wiring.hpp"
#include "nycdesk/transport/udp_socket.hpp"
#include "punch_rendezvous.hpp"

namespace nycdesk {
namespace test {

inline session::PunchWiringConfig LoopbackPunch(const std::shared_ptr<PunchBarrier>& barrier,
                                                std::uint32_t punch_budget_ms =
                                                    session::SessionBudget::Default().punch_ms) {
  session::PunchWiringConfig punch;
  punch.session_id = "sess-164";
  punch.ticket = 0x164164164ULL;
  // 本端必须报**真实**内网地址：报 0.0.0.0 时对端拿到一个不可用的候选，
  // 同网段本该走的那条路会整整缺席（NYCD-164 的根因）。
  punch.self_local_host = "127.0.0.1";
  punch.peer_wait_ms = punch_budget_ms;
  punch.punch.timeout_ms = punch_budget_ms;
  punch.stun_timeout_ms = 100;
  punch.open_socket = [](std::uint16_t) -> std::unique_ptr<transport::UdpSocket> {
    transport::UdpSocket* raw = nullptr;
    if (!IsOk(transport::OpenUdpSocket("127.0.0.1", 0, &raw))) {
      return nullptr;
    }
    return std::unique_ptr<transport::UdpSocket>(raw);
  };
  // 两端都到齐才开打：把"同一个时间窗里两段都被调度上"换成"两端各自走到同一格"。
  // 不这么做的话，慢机器上先到的一端会把预算烧在空等上（COL-257 的两种红法）。
  punch.run_punch = [barrier, punch_budget_ms](
                        session::UdpPathRequest request, Clock& clock,
                        const std::function<void(std::string_view)>& log) {
    if (!barrier->ArriveAndWait(punch_budget_ms)) {
      session::UdpPathResult early;
      early.punch_failure = transport::PunchFailure::kTimeout;
      early.reason = std::string("两端没有同时到达打洞阶段（栅栏等满 ") +
                     std::to_string(punch_budget_ms) + "ms）";
      early.fallback_required = true;
      session::EmitPathLog(log, "p2p_path=udp_failed stage=punch reason=" + early.reason);
      return early;
    }
    return session::OpenUdpPath(std::move(request), clock, log);
  };
  return punch;
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_LOOPBACK_PUNCH_HPP_
