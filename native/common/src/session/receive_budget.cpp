#include "nycdesk/session/receive_budget.hpp"

namespace nycdesk {
namespace session {

std::uint32_t ResolveReceiveSec(int configured_sec, std::uint32_t timeout_ms) {
  if (configured_sec > 0) {
    return static_cast<std::uint32_t>(configured_sec);
  }
  const std::uint32_t whole_seconds = timeout_ms / 1000u;
  return whole_seconds == 0u ? 1u : whole_seconds;
}

int ParseReceiveSecSetting(const std::string& text) {
  // 只认十进制正整数：外部配置写错时宁可退回默认 15 秒，也不要造出一个
  // 「以为配上了、其实收到 0 秒就退」的会话。
  const std::size_t first = text.find_first_not_of(" \t");
  const std::size_t last = text.find_last_not_of(" \t");
  if (first == std::string::npos) {
    return 0;
  }
  const std::string trimmed = text.substr(first, last - first + 1);
  long long value = 0;
  for (const char ch : trimmed) {
    if (ch < '0' || ch > '9') {
      return 0;  // 符号、小数点、字母都不认
    }
    value = value * 10 + (ch - '0');
    if (value > kMaxReceiveSec) {
      return 0;  // 超过一天：按写错处理，不按「想要长会话」处理
    }
  }
  return static_cast<int>(value);
}

}  // namespace session
}  // namespace nycdesk
