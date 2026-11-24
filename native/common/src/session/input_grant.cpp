#include "nycdesk/session/input_grant.hpp"

#include <algorithm>

namespace nycdesk {
namespace session {
namespace {

bool SameDirection(const protocol::Grant& lease, std::string_view direction) noexcept {
  return lease.direction_hint == direction;
}

}  // namespace

const char* GrantOutcomeName(GrantOutcome outcome) noexcept {
  switch (outcome) {
    case GrantOutcome::Ok:
      return "Ok";
    case GrantOutcome::Busy:
      return "Busy";
    case GrantOutcome::GrantDenied:
      return "GrantDenied";
    case GrantOutcome::LeaseExpired:
      return "LeaseExpired";
    case GrantOutcome::Revoked:
      return "Revoked";
    case GrantOutcome::InvalidArgument:
      return "InvalidArgument";
  }
  return "unknown";
}

const char* GrantAuditKindName(GrantAuditKind kind) noexcept {
  switch (kind) {
    case GrantAuditKind::Granted:
      return "granted";
    case GrantAuditKind::Denied:
      return "denied";
    case GrantAuditKind::InputDenied:
      return "input_denied";
    case GrantAuditKind::LeaseExpired:
      return "lease_expired";
    case GrantAuditKind::Revoked:
      return "revoked";
  }
  return "unknown";
}

bool InputGrant::Expired(const protocol::Grant& lease, std::uint64_t now_ms) noexcept {
  // expires_at_ms == 0 约定为「无到期时间」。
  return lease.expires_at_ms != 0 && now_ms >= lease.expires_at_ms;
}

bool InputGrant::LeaseActive(const protocol::Grant& lease, std::uint64_t now_ms) noexcept {
  return !lease.revoked && !Expired(lease, now_ms);
}

GrantOutcome InputGrant::Grant(const protocol::Grant& lease, std::uint64_t now_ms) {
  if (lease.grant_id.empty() || lease.direction_hint.empty() || lease.holder.empty()) {
    return GrantOutcome::InvalidArgument;
  }

  auto existing = std::find_if(leases_.begin(), leases_.end(), [&lease](const protocol::Grant& item) {
    return SameDirection(item, lease.direction_hint);
  });
  if (existing != leases_.end() && LeaseActive(*existing, now_ms)) {
    audit_.push_back({GrantAuditKind::Denied, lease.direction_hint, lease.holder, now_ms});
    return GrantOutcome::Busy;
  }

  if (existing != leases_.end()) {
    *existing = lease;  // 过期/已撤销的旧租约被新租约覆盖
  } else {
    leases_.push_back(lease);
  }
  audit_.push_back({GrantAuditKind::Granted, lease.direction_hint, lease.holder, now_ms});
  return GrantOutcome::Ok;
}

GrantOutcome InputGrant::Accept(std::string_view direction, std::string_view holder,
                                std::uint64_t now_ms) {
  const auto lease = std::find_if(leases_.begin(), leases_.end(),
                                  [direction](const protocol::Grant& item) {
                                    return SameDirection(item, direction);
                                  });
  if (lease == leases_.end()) {
    audit_.push_back({GrantAuditKind::InputDenied, std::string(direction), std::string(holder), now_ms});
    return GrantOutcome::GrantDenied;
  }
  if (lease->revoked) {
    audit_.push_back({GrantAuditKind::InputDenied, lease->direction_hint, std::string(holder), now_ms});
    return GrantOutcome::GrantDenied;
  }
  if (Expired(*lease, now_ms)) {
    audit_.push_back({GrantAuditKind::LeaseExpired, lease->direction_hint, std::string(holder), now_ms});
    return GrantOutcome::LeaseExpired;
  }
  if (!holder.empty() && lease->holder != holder) {
    audit_.push_back({GrantAuditKind::InputDenied, lease->direction_hint, std::string(holder), now_ms});
    return GrantOutcome::GrantDenied;
  }
  return GrantOutcome::Ok;
}

GrantOutcome InputGrant::Revoke(std::string_view grant_id, std::uint64_t now_ms) {
  for (protocol::Grant& lease : leases_) {
    if (lease.grant_id != grant_id || lease.revoked) {
      continue;
    }
    lease.revoked = true;
    audit_.push_back({GrantAuditKind::Revoked, lease.direction_hint, lease.holder, now_ms});
    return GrantOutcome::Ok;
  }
  return GrantOutcome::Ok;  // 幂等：未知或已撤销
}

bool InputGrant::HasActive(std::string_view direction, std::uint64_t now_ms) const {
  const protocol::Grant* lease = Find(direction);
  return lease != nullptr && LeaseActive(*lease, now_ms);
}

const protocol::Grant* InputGrant::Find(std::string_view direction) const {
  const auto lease = std::find_if(leases_.begin(), leases_.end(),
                                  [direction](const protocol::Grant& item) {
                                    return SameDirection(item, direction);
                                  });
  return lease == leases_.end() ? nullptr : &*lease;
}

}  // namespace session
}  // namespace nycdesk
