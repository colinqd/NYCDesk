// 夹具：Grant 结构体缺 revoked 字段（模拟生成物漏字段）。
// 期望：contract_check.py 的 grant_message 判红。

struct Grant {
  std::string grant_id{};
  std::string direction_hint{};
  std::string holder{};
  std::uint64_t expires_at_ms{};
};
