// InputGrant 反证优先单测：先把「不该通过」的路径钉死，再验证正常路径。
#include <cstdint>
#include <string>

#include "mini_test.hpp"
#include "nycdesk/session/input_grant.hpp"

namespace {

using namespace nycdesk;

using nycdesk::session::GrantAuditKind;
using nycdesk::session::GrantOutcome;
using nycdesk::session::InputGrant;

protocol::Grant MakeLease(const std::string& direction, const std::string& holder,
                          std::uint64_t expires_at_ms) {
  protocol::Grant lease;
  lease.grant_id = "grant-" + direction + "-" + holder;
  lease.direction_hint = direction;
  lease.holder = holder;
  lease.expires_at_ms = expires_at_ms;
  return lease;
}

std::size_t AuditCount(const InputGrant& grant, GrantAuditKind kind) {
  std::size_t count = 0;
  for (const auto& event : grant.audit()) {
    if (event.kind == kind) {
      ++count;
    }
  }
  return count;
}

}  // namespace

TEST(input_grant_accept_after_grant_ok) {
  InputGrant grant;
  CHECK_EQ(grant.Grant(MakeLease("client_to_host", "alice", 1000), 0), GrantOutcome::Ok);
  CHECK_EQ(grant.Accept("client_to_host", "alice", 500), GrantOutcome::Ok);
  CHECK(grant.HasActive("client_to_host", 500));
  CHECK_EQ(AuditCount(grant, GrantAuditKind::Granted), static_cast<std::size_t>(1));
}

TEST(input_grant_conflict_busy) {
  InputGrant grant;
  CHECK_EQ(grant.Grant(MakeLease("client_to_host", "alice", 1000), 0), GrantOutcome::Ok);
  CHECK_EQ(grant.Grant(MakeLease("client_to_host", "bob", 2000), 100), GrantOutcome::Busy);

  const protocol::Grant* lease = grant.Find("client_to_host");
  CHECK(lease != nullptr);
  CHECK_EQ(lease->holder, std::string("alice"));
  CHECK_EQ(AuditCount(grant, GrantAuditKind::Denied), static_cast<std::size_t>(1));
}

TEST(input_grant_no_lease_denied_with_audit) {
  InputGrant grant;
  CHECK_EQ(grant.Accept("client_to_host", "alice", 10), GrantOutcome::GrantDenied);
  CHECK_EQ(AuditCount(grant, GrantAuditKind::InputDenied), static_cast<std::size_t>(1));
  CHECK(!grant.HasActive("client_to_host", 10));
}

TEST(input_grant_expired_lease_rejected) {
  InputGrant grant;
  CHECK_EQ(grant.Grant(MakeLease("client_to_host", "alice", 100), 0), GrantOutcome::Ok);
  CHECK_EQ(grant.Accept("client_to_host", "alice", 99), GrantOutcome::Ok);
  CHECK_EQ(grant.Accept("client_to_host", "alice", 100), GrantOutcome::LeaseExpired);
  CHECK_EQ(AuditCount(grant, GrantAuditKind::LeaseExpired), static_cast<std::size_t>(1));
}

TEST(input_grant_revoke_idempotent) {
  InputGrant grant;
  CHECK_EQ(grant.Grant(MakeLease("client_to_host", "alice", 1000), 0), GrantOutcome::Ok);
  CHECK_EQ(grant.Revoke("grant-client_to_host-alice", 10), GrantOutcome::Ok);
  CHECK_EQ(grant.Revoke("grant-client_to_host-alice", 20), GrantOutcome::Ok);
  CHECK_EQ(grant.Revoke("missing", 30), GrantOutcome::Ok);

  CHECK_EQ(AuditCount(grant, GrantAuditKind::Revoked), static_cast<std::size_t>(1));
  CHECK_EQ(grant.Accept("client_to_host", "alice", 40), GrantOutcome::GrantDenied);
  CHECK(!grant.HasActive("client_to_host", 40));
}

TEST(input_grant_regrant_after_expiry_ok) {
  InputGrant grant;
  CHECK_EQ(grant.Grant(MakeLease("client_to_host", "alice", 100), 0), GrantOutcome::Ok);
  CHECK_EQ(grant.Grant(MakeLease("client_to_host", "bob", 500), 200), GrantOutcome::Ok);

  const protocol::Grant* lease = grant.Find("client_to_host");
  CHECK(lease != nullptr);
  CHECK_EQ(lease->holder, std::string("bob"));
  CHECK_EQ(grant.Accept("client_to_host", "bob", 300), GrantOutcome::Ok);
}
