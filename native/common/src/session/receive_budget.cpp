#include "nycdesk/session/receive_budget.hpp"

namespace nycdesk {
namespace session {

std::uint32_t ResolveReceiveSec(int configured_sec) {
  return configured_sec > 0 ? static_cast<std::uint32_t>(configured_sec) : kUnlimitedReceiveSec;
}

int ParseReceiveSecSetting(const std::string& text) {
  // 只认十进制正整数：外部配置写错时回到常驻会话的不限时默认，避免把连接预算误当寿命。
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
