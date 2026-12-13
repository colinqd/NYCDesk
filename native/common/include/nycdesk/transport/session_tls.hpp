// 会话通道的 TLS 建链：客户端 Dial / 服务端 Accept，两端"用不用 TLS、pin 是谁"只在这里实现一次。
//
// 为什么单独成一层（而不是让 runner 各自调 Dial + Handshake）：
//   明文与 TLS 的差别不止"多一次握手"。pin 校验必须发生在**握手内部**、失败必须让整条
//   链路建不起来、且两端都要留下 session_tls= 的痕迹。这三条如果分散在 ClientRunner 与
//   HostRunner 各写一遍，先漏掉的一定是其中一边 —— 那正是本次要修的缺口（媒体与输入明文）。
//
// 明文只有一个入口：SessionTlsConfig::enabled = false（CLI 的 --insecure-plaintext）
// 或 HostConfig::tls_identity = nullptr。两条都会打印 `session_tls=off` 并在 stderr 告警，
// 不存在"因为没配 pin 就自动退回明文"的路径 —— 配置错就是错，不是降级。

#ifndef NYCDESK_TRANSPORT_SESSION_TLS_HPP_
#define NYCDESK_TRANSPORT_SESSION_TLS_HPP_

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace nycdesk {
namespace transport {

struct SessionTlsConfig {
  // 默认开启：这条通道承载屏幕内容与键鼠注入，明文等于把会话广播给同一网段/同一个中继。
  bool enabled{true};
  // 对端（宿主）叶子证书 SPKI 的 SHA-256，64 位 hex。**可选**（方案 §P1）：
  //   * 非空 = 用户/配置显式钉了身份，握手内部严格比对；
  //   * 空   = 不钉身份，改由会话层 SRP-6a + 配对码认证（见 srp_authenticates）。
  std::string peer_spki_pin_sha256_hex;
  // 本次会话会跑 SRP-6a 配对码认证（客户端配了码）。
  //
  // 为什么它是 pin 可以为空的前提：**认证不能两头都空**。既没有 pin 又没有码的会话就是
  // 一条"加密但谁都能冒充"的链路——那比明文更糟，因为它看起来是安全的。
  // 这一位由调用方按"这一次真的会拿码去配对"填，不是按"界面上有个码输入框"填。
  bool srp_authenticates{false};
};

// 建链结果（可选出参）：协商版本与对端 pin。宿主把它写进结构化日志，
// 测试拿它断言"这条会话确实是 1.3 且 pin 匹配"—— 而不是只看进程没报错。
struct SessionTlsInfo {
  std::string negotiated_version;
  std::string peer_pin;
};

// 配置自检：返回非空 = 不可用的人读原因（调用方据此在拨号前失败，别先建 TCP 再报错）。
std::string_view SessionTlsConfigError(const SessionTlsConfig& config);

// 客户端拨号。TLS 开时等价于「TCP + 握手 + （钉身份时）pin 校验」，任一步失败 *out 都是
// nullptr —— 调用方拿不到"握了手但没验身份"的流，也就没有"忘了校验"这种漏检。
//
// info 非空时写入本次建链的版本与对端 SPKI，**失败路径也写对端 SPKI**（"对方是谁"）。
Status DialSession(const Endpoint& endpoint, const SessionTlsConfig& tls, std::uint32_t connect_timeout_ms,
                   Socket** out, SessionTlsInfo* info = nullptr);

// 客户端拨号（中继路径）：TCP 由 DialRelay 交付（已过票据前导），这里只做 TLS 握手 + pin 校验。
//
// 为什么单独一个入口而不是给 DialSession 加个"别拨号"开关：中继路径下 endpoint 根本没有
// 意义（连的是中继，验的是宿主的证书），把两者塞进一个函数会让"到底连了谁"变成隐式知识。
// target_name 只用于 SNI；身份判据始终是 pin（配了的话）。
// transport 只进日志（`session_tls=… role=client transport=udp|relay`）。它是入参而不是由本层
// 猜的原因：同一个入口服务直连/中继/打洞三条腿，写死一个值会让打洞腿的失败日志说"relay"
// ——NYCD-250 的 CI 日志就是这样把"打洞腿握手超时"读成"中继腿"的。
Status DialSessionOver(std::unique_ptr<Socket> tcp, const SessionTlsConfig& tls, const char* target_name,
                       const char* transport, std::uint32_t handshake_timeout_ms, Socket** out,
                       SessionTlsInfo* info = nullptr);

// 服务端接受一条已 Accept 的 TCP。identity 为空 = 明文通道（调用方显式决定，会告警）。
// 握手失败时 *out 保持 nullptr、tcp 被关闭：调用方应当**继续 accept**（老客户端或
// 错 pin 的客户端不该把宿主带走），并在日志里留下这次失败。
Status AcceptSession(std::unique_ptr<Socket> tcp, TlsServerIdentity* identity,
                     std::uint32_t handshake_timeout_ms, std::unique_ptr<Socket>* out,
                     SessionTlsInfo* info = nullptr);

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_SESSION_TLS_HPP_
