// TLS 客户端传输的**纯声明**（平台实现：native/win_media/tls_schannel.cpp）。
//
// 与 socket.hpp 同一条分层纪律：接口在 common、实现在平台，common 里不出现任何
// Windows/Linux 头。返回的 Socket 是"已握手完成、只搬运明文字节"的流——
// 上层（信令客户端）完全不知道底下是 TLS，也不需要知道。
//
// 版本策略（D-026/D-027，NYCD-427）：
//   1. **TLS 1.3 优先**：Win11（build >= 22000）先走 1.3-only 凭据。
//   2. **1.2-legacy 回退**：Win10 及更早（build < 22000；含 1809/22H2 与 Server 2019）
//      的 Schannel 没有可用的 TLS 1.3，直接走 1.2-legacy；Win11 上 1.3 握手失败
//      （对端只支持 1.2，如 Win10 宿主）时，DialTls 换一条新 TCP 用 1.2-legacy 重试一次。
//      两条路径都用 SCHANNEL_CRED + SP_PROT_TLS1_2_CLIENT + SCH_USE_STRONG_CRYPTO，
//      握手后按模式复核协商版本，`negotiated_version` 返回 "1.3" 或 "1.2-legacy"。
//   3. **禁止明文**：没有可用的 TLS 版本就失败；不存在回落到明文的开关。
//   4. **钉身份时必须有 SPKI pin**：`kLeaf` / `kIssuerCA` 配空 pin 直接拒绝连接。没有 pin 的
//      TLS 等价于"信任任何能出示自签证书的对端"，对信令这种会泄漏配对码与候选地址的链路
//      不可接受。会话通道的唯一例外是 `PeerPinSubject::kNone`（方案 §P1：用户没填会话 pin，
//      身份由会话层 SRP-6a + 配对码承担）—— 它是**显式**选择，不是"空串就放行"。
//
// pin 在 1.3 与 1.2 两条路径上共用同一套校验：证书只用于认证，不能因为版本回退就放松。

#ifndef NYCDESK_TRANSPORT_TLS_HPP_
#define NYCDESK_TRANSPORT_TLS_HPP_

#include <cstdint>
#include <string>
#include <string_view>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace nycdesk {
namespace transport {

// 建立一条 TLS 客户端连接（1.3 优先，旧 Schannel 回退 1.2-legacy）。
//
// spki_pin_sha256_hex：被固定身份的 **SubjectPublicKeyInfo DER** 的 SHA-256，
//   64 位十六进制（大小写不敏感）。钉身份时必须非空；pin_subject = kNone 时必须为空。
// pin_subject：身份来源——信令正式连接钉中间 CA（kIssuerCA），会话通道钉叶子（kLeaf）；
//   会话 SRP 路径用 kNone；信令首次 TOFU 探测用 kIssuerCAObserved（验证实际中间 CA
//   确实签发叶子并返回其中间 CA SPKI，但不比较预期 pin）。默认 kLeaf 只是为了让既有
//   会话调用点保持原样；信令客户端必须显式使用 kIssuerCA。
// timeout_ms：TCP 建连 + TLS 握手的**总计**超时。
// negotiated_version：非空时写入实际协商结果（"1.3" / "1.2-legacy"），供日志留证。
// observed_peer_pin：非空时写入**对端实际出示**的身份 SPKI（64 位 hex），**成功与失败都写**。
//   失败路径的意义是"对方是谁"：错 pin 的用户唯一的出路是把配置改成实际指纹，而这个值
//   只存在于握手内部——这里不取出来，上层就只能报一句"连不上"（NYCD-118）。
// 成功时 *out 由调用方 delete；失败时 *out 保持 nullptr。
// 失败码：PinMismatch（身份不符）/ ChainIncomplete（对端没发中间 CA）/ IoError / Timeout。
Status DialTls(const Endpoint& endpoint, std::string_view spki_pin_sha256_hex, std::uint32_t timeout_ms,
               Socket** out, std::string* negotiated_version = nullptr,
               PeerPinSubject pin_subject = PeerPinSubject::kLeaf,
               std::string* observed_peer_pin = nullptr);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_TLS_HPP_
