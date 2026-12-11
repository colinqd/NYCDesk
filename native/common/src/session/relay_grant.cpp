// ApplyRelayGrant 的实现：一个"够不够用"的判据 + 一次带长度保护的拷贝。

#include "nycdesk/session/relay_grant.hpp"

#include <cstdio>
#include <cstring>
#include <iostream>

#include "nycdesk/log/event.hpp"

namespace nycdesk {
namespace session {

Status ApplyRelayGrant(const protocol::SignalingRelay& grant, transport::RelayEndpoint* out,
                       const char* local_role, std::string* error) {
  if (out == nullptr || local_role == nullptr || local_role[0] == '\0') {
    return Status::InvalidArgument;
  }
  // 四个字段缺一个都不行：中继那边 addr/port 决定拨哪、token 决定能不能进、
  // session_id 决定跟谁配。缺任何一个都不是"降级使用"的场景，而是版本不匹配。
  const char* missing = nullptr;
  if (grant.addr.empty()) {
    missing = "addr";
  } else if (grant.port == 0) {
    missing = "port";
  } else if (grant.token.empty()) {
    missing = "token";
  } else if (grant.session_id.empty()) {
    missing = "session_id";
  }
  if (missing != nullptr) {
    if (error != nullptr) {
      *error = std::string("中继授权缺少 ") + missing;
    }
    return Status::InvalidArgument;
  }

  transport::RelayEndpoint filled{};
  const std::size_t host_length = grant.addr.size() < sizeof(filled.host) - 1 ? grant.addr.size()
                                                                             : sizeof(filled.host) - 1;
  std::memcpy(filled.host, grant.addr.data(), host_length);
  filled.host[host_length] = '\0';
  filled.port = grant.port;
  filled.token = grant.token;
  filled.session_id = grant.session_id;
  filled.role = local_role;
  // 票据过期时刻必须带下去：等对端的预算就是「剩余 − 5 秒」（RelayPairBudgetMs），
  // 丢掉它等于又退回那个拍脑袋的 7 秒（COL-248）。
  filled.expires_at_ms = grant.expires_at_ms;
  *out = std::move(filled);
  return Status::Ok;
}

Status ApplyAndLogRelayGrant(const protocol::SignalingRelay& grant, transport::RelayEndpoint* out,
                             const char* local_role, std::string* error) {
  const Status applied = ApplyRelayGrant(grant, out, local_role, error);
  if (!IsOk(applied)) {
    return applied;
  }
  std::printf("relay_grant role=%s session=%s addr=%s:%u expires_at_ms=%llu\n", local_role,
              grant.session_id.c_str(), grant.addr.c_str(), static_cast<unsigned>(grant.port),
              static_cast<unsigned long long>(grant.expires_at_ms));
  std::fflush(stdout);
  log::Event event("relay.grant");
  event.Role(local_role).Text("session", grant.session_id).Count("port", grant.port);
  log::EventSink(std::cout).Write(event);
  return Status::Ok;
}

}  // namespace session
}  // namespace nycdesk
