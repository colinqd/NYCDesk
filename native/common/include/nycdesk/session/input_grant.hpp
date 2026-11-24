// 输入租约：把「谁能往某个方向注入键鼠」变成可审计的显式授权。
//
// 为什么单独一层：会话是双向的，两个方向都可能注入。没有租约时，"两端的注入互相
// 覆盖"只能靠上层约定；有租约后，拒绝原因（无租约/过期/他人持有）就是协议事实，
// 且每次拒绝都留一条审计事件，便于 e2e 脚本与安全评审对账。
//
// 本类是纯内存状态机：不读时钟、不发消息、不碰 OS。`now_ms` 由调用方传入。

#ifndef NYCDESK_SESSION_INPUT_GRANT_HPP_
#define NYCDESK_SESSION_INPUT_GRANT_HPP_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

enum class GrantOutcome : std::uint8_t {
  Ok = 0,            // 获得/持有有效租约
  Busy = 1,          // Grant：该方向已有未过期、未撤销租约
  GrantDenied = 2,   // Accept：没有租约 / holder 不匹配 / 已撤销
  LeaseExpired = 3,  // Accept：租约存在但已过期
  Revoked = 4,       // 保留值（Revoke 成功统一返回 Ok，便于幂等调用）
  InvalidArgument = 5,  // Grant：必填字段为空
};

const char* GrantOutcomeName(GrantOutcome outcome) noexcept;

enum class GrantAuditKind : std::uint8_t {
  Granted,
  Denied,
  InputDenied,
  LeaseExpired,
  Revoked,
};

const char* GrantAuditKindName(GrantAuditKind kind) noexcept;

struct GrantAuditEvent {
  GrantAuditKind kind{GrantAuditKind::Granted};
  std::string direction;
  std::string holder;
  std::uint64_t at_ms{0};
};

class InputGrant {
 public:
  // 申请/覆盖租约。必填字段为空返回 InvalidArgument 且不产生任何状态或审计。
  GrantOutcome Grant(const protocol::Grant& lease, std::uint64_t now_ms);

  // 校验某方向此刻能否注入。holder 为空表示只校验方向。
  GrantOutcome Accept(std::string_view direction, std::string_view holder, std::uint64_t now_ms);

  // 幂等：未知/已撤销 id 返回 Ok；只有本次真正撤销才记一条 Revoked 审计。
  GrantOutcome Revoke(std::string_view grant_id, std::uint64_t now_ms);

  bool HasActive(std::string_view direction, std::uint64_t now_ms) const;
  const protocol::Grant* Find(std::string_view direction) const;

  const std::vector<GrantAuditEvent>& audit() const noexcept { return audit_; }

 private:
  static bool LeaseActive(const protocol::Grant& lease, std::uint64_t now_ms) noexcept;
  static bool Expired(const protocol::Grant& lease, std::uint64_t now_ms) noexcept;

  std::vector<protocol::Grant> leases_;
  std::vector<GrantAuditEvent> audit_;
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_INPUT_GRANT_HPP_
