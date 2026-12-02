// session.error（id=10）的统一上报点：host / client 两个 runner 共用一份口径。
//
// 为什么抽出来而不是各写一份：两份 fprintf + log::Event 会立刻被 dup 门禁判成重复块，
// 但比门禁更重要的是口径 —— 下一次给事件加字段（比如 retry_after_ms）时，两份实现一定
// 漂移，而「谁的日志里少了这个字段」只能靠人对比两份代码才发现。
//
// 分工：stderr 行给人看（带完整 message，联调时直接读终端），结构化事件给脚本看
// （字段走 log::Event 的敏感键过滤，不把自由文本原样塞进 JSON 之外的通道）。

#ifndef NYCDESK_SESSION_PEER_ERROR_REPORT_HPP_
#define NYCDESK_SESSION_PEER_ERROR_REPORT_HPP_

#include <cstdio>
#include <string_view>

#include "nycdesk/log/event.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

inline void ReportPeerError(log::EventSink& sink, std::string_view role,
                            const protocol::Error& error) {
  std::fprintf(stderr, "%.*s: peer session.error code=%s message=%s\n", static_cast<int>(role.size()),
               role.data(), error.code.c_str(), error.message.c_str());
  log::Event event("session.error");
  event.Role(role).ErrorCode(error.code).Text("message", error.message);
  sink.Write(event);
}

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_PEER_ERROR_REPORT_HPP_
