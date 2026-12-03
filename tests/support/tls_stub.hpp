// `RunHost` 在 MinGW 工程里需要的 TLS 出口替身（只给测试可执行文件用）。
//
// 为什么这两个函数必须有替身：RunHost 是产品会话层，它引用平台层提供的
// `CreateTlsProvider` / `DialTls`（Windows = Schannel 在 win_media，Linux = OpenSSL 在
// linux_media），而 MinGW 那套 CMake 只有 common + 单测（平台层不进本构建）。于是"把
// RunHost 编进一个 MinGW 可执行文件"必然缺这两个符号。
//
// 为什么替身是"如实说不支持"而不是假装能用：用到它们的测试走的是**明文会话**，这两个出口
// 一次都不会被调用。替成 NotSupported 之后，真有人在这个目标上启用 TLS 会当场看到明确的
// 失败，而不是"链不上"或者更糟的"静默按明文跑"。
//
// 为什么是「头文件声明 + 一份 .cpp 定义」而不是各自复制：此前 host_parent_gone 与
// viewport_ack_truth 两个目标各带一份逐字节相同的替身，dup 门禁把第二份算成新增重复
// （2026-12-02 实测 +172 token）。抽成一份实现之后，两个目标各自链接同一个对象文件。

#ifndef NYCDESK_TESTS_TLS_STUB_HPP_
#define NYCDESK_TESTS_TLS_STUB_HPP_

#include <cstdint>
#include <string>
#include <string_view>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace nycdesk {
namespace transport {

Status CreateTlsProvider(TlsProvider** out);
Status DialTls(const Endpoint& endpoint, std::string_view spki_pin_sha256_hex,
               std::uint32_t timeout_ms, Socket** out, std::string* negotiated_version,
               PeerPinSubject pin_subject, std::string* observed_peer_pin);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_TLS_STUB_HPP_
