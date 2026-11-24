// 夹具：LEASE_EXPIRED 与 CAPABILITY_UNSUPPORTED 的 id 互换（16 <-> 17）。
// 期望：contract_check.py 的 new_errors 判红。

enum class ErrorCode : std::uint8_t {
  RoleConflict = 14,
  GrantDenied = 15,
  CapabilityUnsupported = 17,
  LeaseExpired = 16,
};
