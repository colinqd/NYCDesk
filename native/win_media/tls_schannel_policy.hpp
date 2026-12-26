// TLS 版本策略（NYCD-427）：Win11（build >= 22000）先走 1.3-only；Win10 及更早走 1.2-legacy。
//
// 为什么按 OS build 而不是「先试 1.3 凭据，失败再回退」：
// Win10 22H2 上 SCH_CREDENTIALS(v5) 的 AcquireCredentialsHandle 会成功（不像 1809 返回
// 0x80090331），但 Schannel 实际只能谈 TLS 1.2 —— 先试后判会协商到 1.2，再被握手后的
// 版本复核拒绝，表现是「握手成功又立刻断开」（NYCD-427 现场）。
// Win11 上 1.3 握手失败（对端只支持 1.2，如 Win10 宿主）时，DialTls 换一条新 TCP 用
// 1.2-legacy 重试一次；1.3 路径本身仍拒绝降级（modern credential 禁掉 1.2 及以下）。
// 1.2-legacy 仍用 SCHANNEL_CRED + SP_PROT_TLS1_2_CLIENT + SCH_USE_STRONG_CRYPTO，
// 并共用同一套 SPKI pin 校验；不存在「任意版本」或明文回退。

#ifndef NYCDESK_WIN_MEDIA_TLS_SCHANNEL_POLICY_HPP_
#define NYCDESK_WIN_MEDIA_TLS_SCHANNEL_POLICY_HPP_

#include <cstdint>

#include "windows_version.hpp"

namespace nycdesk {
namespace transport {
namespace tls_detail {

// Windows 11 的首个 build（21H2）。Win10 所有版本（<= 19045）与 Server 2019（17763）
// 的 Schannel 没有可用的 TLS 1.3；Win11（22000+）才有。
constexpr std::uint32_t kFirstWindows11Build = 22000;

// 纯决策：build < 22000 → 1.2-legacy；>= 22000 → 1.3-only。
// 取不到 build（0）时保守走 1.2-legacy：至少还能连 -tls-min 1.2 的服务器。
constexpr bool ShouldUseLegacyTls12ForBuild(std::uint32_t build_number) noexcept {
  return build_number < kFirstWindows11Build;
}

inline bool ShouldUseLegacyTls12() {
  return ShouldUseLegacyTls12ForBuild(CurrentWindowsBuildNumber());
}

}  // namespace tls_detail
}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_TLS_SCHANNEL_POLICY_HPP_
