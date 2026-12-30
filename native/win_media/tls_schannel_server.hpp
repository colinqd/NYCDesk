// 会话通道 TLS 服务端的**平台私有**声明（不进 include/）。
//
// 证书生成、服务端凭据与 AcceptSecurityContext 循环都在 tls_schannel_server_core.hpp 里 ——
// 产品与回环用例共用同一份。这里只留「身份从哪来」（PFX / 进程内自签）与「要不要双向认证」，
// 也就是策略。放在这里的东西都不是契约：产品侧只用 CreateTlsServerIdentity + MakeProvider。

#ifndef NYCDESK_WIN_MEDIA_TLS_SCHANNEL_SERVER_HPP_
#define NYCDESK_WIN_MEDIA_TLS_SCHANNEL_SERVER_HPP_

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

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
  // AcquireCredentialsHandle 报凭据/密钥容器不可用（SEC_E_UNKNOWN_CREDENTIALS 0x8009030D 或
  // SEC_E_NO_CREDENTIALS 0x8009030E）时向它要一份新证书再试一次。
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
  PCCERT_CONTEXT certificate() const;

  // 测试用：本次 PFX 导入生成的持久容器名（空 = 非 PFX 路径或导入失败）。
  const std::wstring& key_container() const { return pfx_container_; }

  // 自愈入口：重新导入一次 PFX 并换掉手里的证书上下文，返回新上下文（失败返回 nullptr）。
  //
  // 为什么需要：`AcquireCredentialsHandle` 报 SEC_E_UNKNOWN_CREDENTIALS(0x8009030D) 时，
  // 证书绑定的密钥容器已经不在用户 KSP 里（诊断行的 private_key=0 / key_err=0x80090016）。
  // 持久身份的容器不随进程退出删除；这里是兜底：容器被外部删掉（或异常状态）时，
  // 重新导入同一份 PFX 会按原容器名重建它，SPKI pin 不变（TOFU 判据不能被自愈破坏）。
  PCCERT_CONTEXT ReimportCertificate();

 private:
  Status ComputePin();
  PCCERT_CONTEXT cert() const { return pfx_cert_ != nullptr ? pfx_cert_ : ephemeral_.certificate(); }

  tls_core::EphemeralIdentity ephemeral_;  // 一次性自签路径的身份（默认，开发/测试）
  PCCERT_CONTEXT pfx_cert_{nullptr};       // PFX 路径的证书
  // 旧证书上下文：自愈换上下文时不立即释放 —— 其它 provider 可能还握着旧指针。
  // 身份对象析构时统一释放（个数 = 自愈次数，极小）。
  std::vector<PCCERT_CONTEXT> retired_certs_;
  // 证书绑定的 CNG 密钥容器名（从 PFX 导入的证书的 CERT_KEY_PROV_INFO 取回）。
  // 持久身份（stored）的容器属于身份文件，跨重启复用、析构不删；只有部署 PFX 按次
  // 导入的进程私有容器才在析构时清理（见 persistent_container_）。
  std::wstring pfx_container_;
  // 重新导入所需的来源。只有 PFX 路径有；自签路径留空（ReimportCertificate 返回 nullptr）。
  std::string pfx_path_;
  std::string pfx_password_;
  std::uint32_t pfx_flags_{0};
  // true = 容器是持久身份的落点（stored 路径）：导入时允许覆盖同名容器、析构/重新导入都不删。
  // false = 部署 PFX 按次导入的容器：析构时按名清理，避免用户 KSP 每启动一次多一个容器。
  bool persistent_container_{false};
  mutable std::mutex cert_mu_;  // 保护 pfx_cert_/retired_certs_/pfx_container_（自愈与 MakeProvider 并发）
  std::string pin_;
  std::string required_client_pin_;
};

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_TLS_SCHANNEL_SERVER_HPP_
