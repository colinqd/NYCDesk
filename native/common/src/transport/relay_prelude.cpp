// 中继前导协议的**纯逻辑**部分（格式化与解析）。
//
// 单独一个 TU 的理由：这一小段没有平台依赖，因此能被 MinGW 侧的 ctest 直接覆盖。
// 如果把它和 DialRelay 放在一起，整个文件都要依赖平台的 transport::Dial，
// 于是"中继应答解析"就没有任何单测能碰到 —— 而它正是安全判定（PAIRED 还是 ERR）的入口。

#include "nycdesk/transport/relay.hpp"

#include <algorithm>
#include <cctype>

namespace nycdesk {
namespace transport {
namespace {

std::string_view Trim(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' ||
                           text.front() == '\n')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
                           text.back() == '\n')) {
    text.remove_suffix(1);
  }
  return text;
}

// 按空白切成最多 2 段：第一段是状态词，其余是 detail。
// 用 last_space 切而不是 std::vector：这里只需要两段，且 token 里不可能有空格。
std::pair<std::string_view, std::string_view> SplitHead(std::string_view text) {
  const std::string_view trimmed = Trim(text);
  const std::size_t space = trimmed.find(' ');
  if (space == std::string_view::npos) {
    return {trimmed, std::string_view{}};
  }
  return {trimmed.substr(0, space), Trim(trimmed.substr(space + 1))};
}

}  // namespace

std::string FormatRelayPrelude(const RelayEndpoint& endpoint) {
  // 字段顺序与中继侧的解析保持一致：魔数 角色 会话 票据。
  return std::string("NYCDESK-RELAY/1 ") + endpoint.role + " " + endpoint.session_id + " " +
         endpoint.token + "\n";
}

RelayReply ParseRelayReply(std::string_view line) {
  const auto [head, detail] = SplitHead(line);
  RelayReply reply;
  if (head == "OK") {
    reply.kind = RelayReplyKind::Ok;
    reply.detail = std::string(detail);
  } else if (head == "PAIRED") {
    reply.kind = RelayReplyKind::Paired;
  } else if (head == "ERR") {
    reply.kind = RelayReplyKind::Error;
    reply.detail = std::string(detail);
  }
  return reply;
}

}  // namespace transport
}  // namespace nycdesk
