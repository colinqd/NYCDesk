// 会话通道 TLS 服务端的**平台私有**声明（不进 include/）。
//
// 证书生成、服务端凭据与 AcceptSecurityContext 循环都在 tls_schannel_server_core.hpp 里 ——
// 产品与回环用例共用同一份。这里只留「身份从哪来」（PFX / 进程内自签）与「要不要双向认证」，
// 也就是策略。放在这里的东西都不是契约：产品侧只用 CreateTlsServerIdentity + MakeProvider。

#ifndef NYCDESK_WIN_MEDIA_TLS_SCHANNEL_SERVER_HPP_
#define NYCDESK_WIN_MEDIA_TLS_SCHANNEL_SERVER_HPP_

#include <cstdint>
#include <memory>
#include <string>

#include "tls_schannel_server_core.hpp"
#include "tls_schannel_stream.hpp"

namespace nycdesk {
namespace transport {

// 一条连接一个：AcceptSecurityContext 的安全上下文不能复用。
// 记录层用组合（一个 SchannelStream）而不是继承：TlsServerProvider 不继承 TlsStream，
// 所以这里不会出现"两个 TlsStream 基类"的菱形。
class SchannelServerIdentity;

class SchannelServerProvider final : public TlsServerProvider {
 public:
  // `identity` 非拥有，可为空（自签路径没有可重新导入的来源）。它只用于自愈：
  // AcquireCredentialsHandle 报 SEC_E_NO_CREDENTIALS 时向它要一份新证书再试一次。
  SchannelServerProvider(PCCERT_CONTEXT cert, const std::string& required_client_pin,
                         SchannelServerIdentity* identity = nullptr);
  ~SchannelServerProvider() override;

  Status HandshakeServer(Socket* tcp, std::uint32_t timeout_ms, TlsStream** out) override;

 private:
  PCCERT_CONTEXT cert_{nullptr};            // 非拥有：证书/容器由 identity 持有
  SchannelServerIdentity* identity_{nullptr};  // 非拥有：自愈时重新导入证书
  std::string required_client_pin_;         // 空 = 不要求客户端证书
  std::unique_ptr<tls_detail::SchannelStream> stream_;
};

class SchannelServerIdentity final : public TlsServerIdentity {
 public:
  ~SchannelServerIdentity() override;

  // 返回 Failed/InvalidArgument 时对象自毁，调用方不必 Close。
  Status Load(const TlsServerIdentityOptions& options, TlsServerIdentityInfo* info);

  std::string_view SpkiPin() const override { return pin_; }

  Status MakeProvider(TlsServerProvider** out) override;

  void SetRequiredClientPin(std::string pin) { required_client_pin_ = std::move(pin); }

  // 平台内部用：证书上下文本身。
  PCCERT_CONTEXT certificate() const { return cert(); }

  // 测试用：本次 PFX 导入生成的持久容器名（空 = 非 PFX 路径或导入失败）。
  const std::wstring& key_container() const { return pfx_container_; }

  // 自愈入口：重新导入一次 PFX 并换掉手里的证书上下文，返回新上下文（失败返回 nullptr）。
  //
  // 为什么需要：`AcquireCredentialsHandle` 报 SEC_E_NO_CREDENTIALS(0x8009030D) 时，
  // 手里的上下文/私钥句柄已经不可用。现场表现是「宿主启动后 5~41 分钟突然连不上、
  // 重启即恢复」，而同一时刻 openssl 直连是好的 —— 典型的句柄失效而不是证书坏了。
  // 根因修法是让上下文真的归自己所有（见 LoadCertificateFromPfx 的 CertDuplicate），
  // 这里是兜底：一次重新导入就能把「放着不动就连不上」变成自恢复。
  PCCERT_CONTEXT ReimportCertificate();

 private:
  Status ComputePin();
  PCCERT_CONTEXT cert() const { return pfx_cert_ != nullptr ? pfx_cert_ : ephemeral_.certificate(); }

  tls_core::EphemeralIdentity ephemeral_;  // 一次性自签路径的身份（默认，开发/测试）
  PCCERT_CONTEXT pfx_cert_{nullptr};       // PFX 路径的证书
  // PFXImportCertStore 为本次导入生成的持久容器名（每次导入都是新的随机名）。
  // 析构/重新导入时按名删掉自己导入的那一份，避免每启动一次就在用户 KSP 里多一个容器。
  std::wstring pfx_container_;
  // 重新导入所需的来源。只有 PFX 路径有；自签路径留空（ReimportCertificate 返回 nullptr）。
  std::string pfx_path_;
  std::string pfx_password_;
  std::uint32_t pfx_flags_{0};
  std::string pin_;
  std::string required_client_pin_;
};

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_TLS_SCHANNEL_SERVER_HPP_
