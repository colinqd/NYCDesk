#include "nycdesk/session/inject_gate.hpp"

#if defined(_WIN32)
#include <windows.h>
#else
#include <cstdlib>
#include <cstring>
#endif

namespace nycdesk {
namespace session {

bool AllowInjectEnv() noexcept {
#if defined(_WIN32)
  // 用 Win32 读环境变量：std::getenv 在 MSVC /W4 /WX 下是 C4996，而
  // _CRT_SECURE_NO_WARNINGS 是全局开关，为一行判定关掉整个目标的弃用检查不值得。
  char buffer[8] = {0};
  const DWORD written = ::GetEnvironmentVariableA("NYCDESK_ALLOW_INJECT", buffer,
                                                 static_cast<DWORD>(sizeof(buffer)));
  return written == 1 && buffer[0] == '1';
#else
  const char* value = std::getenv("NYCDESK_ALLOW_INJECT");
  return value != nullptr && std::strcmp(value, "1") == 0;
#endif
}

}  // namespace session
}  // namespace nycdesk
