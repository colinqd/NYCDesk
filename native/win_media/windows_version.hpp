// 当前 Windows build（RtlGetVersion）：TLS 版本策略的唯一 OS 判据。
//
// 为什么不用 GetVersionEx：它受 manifest 影响（没声明 Win10 兼容时恒报 6.2），
// 而 Win10 22H2 与 Win11 的 build 差正是「Schannel 有没有可用的 TLS 1.3」的分界（NYCD-427）。
// RtlGetVersion 直接问内核，不读 manifest。

#ifndef NYCDESK_WIN_MEDIA_WINDOWS_VERSION_HPP_
#define NYCDESK_WIN_MEDIA_WINDOWS_VERSION_HPP_

#include <cstdint>

namespace nycdesk {
namespace transport {
namespace tls_detail {

// 取不到（ntdll 缺符号/调用失败）返回 0；调用方按保守路径处理。
std::uint32_t CurrentWindowsBuildNumber();

}  // namespace tls_detail
}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_WINDOWS_VERSION_HPP_
