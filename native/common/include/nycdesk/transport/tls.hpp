// TLS 1.3 客户端传输的**纯声明**（平台实现：native/win_media/tls_schannel.cpp）。
//
// 与 socket.hpp 同一条分层纪律：接口在 common、实现在平台，common 里不出现任何
// Windows/Linux 头。返回的 Socket 是"已握手完成、只搬运明文字节"的流——
// 上层（信令客户端）完全不知道底下是 TLS，也不需要知道。
//
// 三条硬约束（E7）：
//   1. **只允许 TLS 1.3**：实现必须在握手后复核协商版本，不等于 1.3 即失败。
//      仅仅"配置里禁用 1.2"不够——配置被误读时没有任何运行时证据。
//   2. **必须提供 SPKI pin**：空 pin 直接拒绝连接。没有 pin 的 TLS 等价于
//      "信任任何能出示自签证书的对端"，对信令这种会泄漏配对码与候选地址的链路不可接受。
//   3. 不提供 `insecure` 开关：需要自签证书时把叶子证书公钥的 SHA-256 交给 --tls-pin，
//      而不是关掉校验。

#ifndef NYCDESK_TRANSPORT_TLS_HPP_
#define NYCDESK_TRANSPORT_TLS_HPP_

#include <cstdint>
#include <string_view>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/socket.hpp"

namespace nycdesk {
namespace transport {

// 建立一条 TLS 1.3 客户端连接。
//
// spki_pin_sha256_hex：对端叶子证书 **SubjectPublicKeyInfo DER** 的 SHA-256，
//   64 位十六进制（大小写不敏感）。必须非空。
// timeout_ms：TCP 建连 + TLS 握手的**总计**超时。
// 成功时 *out 由调用方 delete；失败时 *out 保持 nullptr。
Status DialTls13(const Endpoint& endpoint, std::string_view spki_pin_sha256_hex, std::uint32_t timeout_ms,
                 Socket** out);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_TLS_HPP_
