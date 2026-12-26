// TLS 版本策略（NYCD-427）：Win10 22H2 上 SCH_CREDENTIALS(v5) 的 AcquireCredentialsHandle
// 会成功，但 Schannel 实际只能谈 TLS 1.2 —— 凭据路径必须按 OS build 选，不能「先试 1.3」。
//
// 这里钉住决策函数的边界：Win10 1809 (17763) / Win10 22H2 (19045) → 1.2-legacy；
// Win11 21H2 (22000) / 24H2 (26100) → 1.3-only；边界 21999/22000 各一条。
// 另验 CurrentWindowsBuildNumber() 在本机可读（>= 10240），且 ShouldUseLegacyTls12() 与
// 决策函数对同一 build 的结论一致。

#include <cstdint>
#include <cstdio>

#include "tls_schannel_policy.hpp"
#include "windows_version.hpp"
#include "win_test_support.hpp"

namespace {

using nycdesk::transport::tls_detail::CurrentWindowsBuildNumber;
using nycdesk::transport::tls_detail::kFirstWindows11Build;
using nycdesk::transport::tls_detail::ShouldUseLegacyTls12;
using nycdesk::transport::tls_detail::ShouldUseLegacyTls12ForBuild;

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);

  CHECK(ShouldUseLegacyTls12ForBuild(17763));  // Win10 1809 / Server 2019
  CHECK(ShouldUseLegacyTls12ForBuild(19045));  // Win10 22H2（现场那台）
  CHECK(ShouldUseLegacyTls12ForBuild(kFirstWindows11Build - 1));
  CHECK(!ShouldUseLegacyTls12ForBuild(kFirstWindows11Build));  // Win11 21H2
  CHECK(!ShouldUseLegacyTls12ForBuild(22631));                 // Win11 23H2
  CHECK(!ShouldUseLegacyTls12ForBuild(26100));                 // Win11 24H2
  CHECK(ShouldUseLegacyTls12ForBuild(0));                      // 取不到 build：保守走 1.2

  const std::uint32_t build = CurrentWindowsBuildNumber();
  std::printf("tls_policy: host_build=%u legacy=%d\n", static_cast<unsigned>(build),
              ShouldUseLegacyTls12() ? 1 : 0);
  CHECK(build >= 10240);  // Windows 10 的首个 build；0 说明 RtlGetVersion 没跑通
  CHECK(ShouldUseLegacyTls12() == ShouldUseLegacyTls12ForBuild(build));
  return win_test::Finish("tls_policy");
}
