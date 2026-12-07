// 客户端打洞回调的唯一实现；取舍见 punch_source.hpp。

#include "nycdesk/signaling/punch_source.hpp"

#include <utility>

#include "nycdesk/signaling/punch_exchange.hpp"

namespace nycdesk {
namespace signaling {

PunchCallback MakeClientPunchSource(Client* signaling, const ClientPunchOptions& options,
                                    Clock& clock) {
  if (signaling == nullptr || options.session_id.empty()) {
    return nullptr;
  }
  // 所有权在调用方（信令连接活到会话结束）；这里只拿裸指针捕获。
  return [signaling, options, &clock](const std::atomic<bool>* cancel,
                                      std::unique_ptr<transport::Socket>* out,
                                      std::string* reason,
                                      session::LinkFacts* facts) -> Status {
    if (signaling == nullptr || out == nullptr) {
      return Status::InvalidArgument;
    }
    ClientPunchExchange exchange(signaling);
    session::PunchWiringConfig punch;
    punch.session_id = options.session_id;
    punch.ticket = options.ticket;
    punch.stun_candidates = options.stun_candidates;
    punch.punch.timeout_ms = options.punch_timeout_ms;
    punch.self_local_host = options.self_local_host;
    punch.open_socket = session::OpenPunchSocket;
    punch.cancel = cancel;
    return session::RunPunchSource(session::PunchRole::kClient, exchange, punch, clock, out,
                                   reason, facts);
  };
}

}  // namespace signaling
}  // namespace nycdesk
