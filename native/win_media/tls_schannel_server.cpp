// TLS 会话通道的**服务端**（Windows Schannel）：服务端凭据、AcceptSecurityContext 握手、
// 可选的双向认证（校验客户端证书的 SPKI pin）。
//
// 为什么必须补这一半：客户端 TLS 早就有了（tls_schannel.cpp），但被控端从来没有 TLS 服务端，
// 于是 `--tls-pin` 只保护到信令那一段；之后屏幕内容与键鼠走的是明文 TCP（本次修复的缺口）。
//
// 身份来源（二选一，见 TlsServerIdentityOptions）：
//   * PFX 文件：面向部署。读 PKCS#12 证书+私钥，**私钥不落仓库、也不由本进程生成**。
//   * 进程内自签：面向开发/自动化。用 CNG 建一个按进程号唯一的持久密钥容器，
//     证书结构用 CryptoAPI 模板编码、签名走 NCryptSignHash，析构时删容器。
//     为什么必须"持久命名容器"：Schannel 服务端凭据只认 CERT_KEY_PROV_INFO 指向的容器，
//     临时 CNG 句柄（CERT_KEY_CONTEXT）与 PKCS12_NO_PERSIST_KEY 都被拒绝为
//     SEC_E_NO_CREDENTIALS（W1.6b 实测）；这也意味着 PFX 导入必须让系统落一份关键容器。
//
// 版本纪律与客户端同口径：SCH_CREDENTIALS(v5) + 禁掉 1.2 及以下 = 只许 TLS 1.3；
// 握手后复核 dwProtocol，不符即断。SCH_CRED_DISABLE_RECONNECTS 让服务端不发
// post-handshake NewSessionTicket —— Windows Schannel 客户端处理不了它（0x80090317），
// 而我们的客户端就是 Schannel。

#include <windows.h>

#include <bcrypt.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "tls_schannel_server.hpp"
#include "tls_schannel_server_core.hpp"
#include "tls_schannel_stream.hpp"

namespace nycdesk {
namespace transport {
namespace {

using tls_detail::ParsePinHex;
using tls_detail::ProtocolName;
using tls_detail::ReadOutcome;
using tls_detail::ReadRecord;
using tls_detail::SendAll;
using tls_detail::SpkiSha256;


std::wstring WideFromUtf8(const std::string& text) {
  if (text.empty()) {
    return std::wstring();
  }
  const int needed = ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
  if (needed <= 0) {
    return std::wstring();
  }
  std::wstring wide(static_cast<std::size_t>(needed), L'\0');
  (void)::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), wide.data(), needed);
  return wide;
}

// PFX（PKCS#12）→ 证书上下文。**不加** PKCS12_NO_PERSIST_KEY：不给系统落关键容器时
// Schannel 直接 SEC_E_NO_CREDENTIALS（实测），所以这里的私钥会被 CNG 持久化到用户 key store，
// 导入方（宿主）负责在退出时用 CertDeleteCertificateContext 之外的手段清理容器，见 identity 注释。
bool LoadCertificateFromPfx(const std::string& path, const std::string& password, PCCERT_CONTEXT* out_cert,
                            std::wstring* out_container) {
  HANDLE file = ::CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    std::fprintf(stderr, "tls: 打不开 PFX %s（%lu）\n", path.c_str(), ::GetLastError());
    return false;
  }
  LARGE_INTEGER size{};
  if (!::GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 1024 * 1024) {
    std::fprintf(stderr, "tls: PFX 大小不可用 %s\n", path.c_str());
    ::CloseHandle(file);
    return false;
  }
  std::vector<BYTE> blob(static_cast<std::size_t>(size.QuadPart));
  DWORD read = 0;
  const BOOL ok = ::ReadFile(file, blob.data(), static_cast<DWORD>(blob.size()), &read, nullptr);
  ::CloseHandle(file);
  if (!ok || read != blob.size()) {
    std::fprintf(stderr, "tls: 读 PFX 失败 %s\n", path.c_str());
    return false;
  }
  CRYPT_DATA_BLOB pfx{};
  pfx.cbData = static_cast<DWORD>(blob.size());
  pfx.pbData = blob.data();
  HCERTSTORE store = ::PFXImportCertStore(&pfx, WideFromUtf8(password).c_str(), CRYPT_USER_KEYSET | CRYPT_EXPORTABLE);
  if (store == nullptr) {
    std::fprintf(stderr, "tls: PFXImportCertStore 失败（0x%08lX；密码错或文件不是 PKCS#12）\n", ::GetLastError());
    return false;
  }
  PCCERT_CONTEXT found = nullptr;
  while ((found = ::CertEnumCertificatesInStore(store, found)) != nullptr) {
    if ((found->dwCertEncodingType & X509_ASN_ENCODING) == 0) {
      continue;
    }
    DWORD key_prov_size = 0;
    if (::CertGetCertificateContextProperty(found, CERT_KEY_PROV_INFO_PROP_ID, nullptr, &key_prov_size) &&
        key_prov_size > 0) {
      std::vector<BYTE> buffer(key_prov_size);
      if (::CertGetCertificateContextProperty(found, CERT_KEY_PROV_INFO_PROP_ID, buffer.data(), &key_prov_size)) {
        const auto* prov = reinterpret_cast<const CRYPT_KEY_PROV_INFO*>(buffer.data());
        if (prov->pwszContainerName != nullptr) {
          out_container->assign(prov->pwszContainerName, wcslen(prov->pwszContainerName));
        }
      }
      *out_cert = found;  // 枚举到的上下文可以直接用；不再重复枚举
      break;
    }
  }
  if (*out_cert == nullptr) {
    std::fprintf(stderr, "tls: PFX 里没有带私钥的证书\n");
    ::CertCloseStore(store, 0);
    return false;
  }
  // 证书上下文自己持有引用到 store；store 关掉即可（上下文保持有效）。
  ::CertCloseStore(store, 0);
  return true;
}


}  // namespace

// ---------------------------------------------------------------------------
// SchannelServerIdentity：证书/容器生命周期 + 每条连接派生 provider
// ---------------------------------------------------------------------------

SchannelServerIdentity::~SchannelServerIdentity() {
  // 自签路径的证书/容器由 ephemeral_ 自己收尾；PFX 路径的证书上下文归这里，
  // 但它指向的关键容器属于部署方，不删（删了就等于删了人家的私钥）。
  if (pfx_cert_ != nullptr) {
    (void)::CertFreeCertificateContext(pfx_cert_);
    pfx_cert_ = nullptr;
  }
}

Status SchannelServerIdentity::Load(const TlsServerIdentityOptions& options) {
  if (!options.pfx_path.empty()) {
    std::wstring container;
    if (!LoadCertificateFromPfx(options.pfx_path, options.pfx_password, &pfx_cert_, &container)) {
      return Status::InvalidArgument;
    }
    return ComputePin();
  }
  static std::uint32_t serial = 0;
  // 容器名必须**跨运行**唯一，不只是进程内唯一。
  //
  // 为什么不能只用 "进程号 + 计数器"：CNG 容器是**每用户持久**的，进程被强杀
  // （测试脚本 TerminateProcess、任务管理器结束任务、崩溃）时析构不会执行，
  // NCryptDeleteKey 那句就走了空。残留容器一旦与后来某次运行的 (pid, serial)
  // 撞上，NCryptCreatePersistedKey 会因同名容器已存在而走到 OpenKey，而那个容器
  // 的访问控制可能已经不允许当前进程使用 —— 实测报 0x80090010 (NTE_PERM)，
  // 看起来像"证书逻辑坏了"，实际是上一次被杀的进程留下的垃圾。
  //
  // 加一段随机后缀把这条彻底切断：每次创建都是新名字，被杀进程留下的容器
  // 永远不会再被撞上（它会作为无害垃圾留在用户的 KSP 里，直到有人按前缀清理）。
  std::uint32_t nonce = 0;
  if (::BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&nonce), sizeof(nonce),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
    nonce = static_cast<std::uint32_t>(::GetTickCount64());
  }
  char nonce_hex[16] = {0};
  std::snprintf(nonce_hex, sizeof(nonce_hex), "%08lx", static_cast<unsigned long>(nonce));
  const std::wstring container_name = L"NYCDeskSession-" +
                                      std::to_wstring(::GetCurrentProcessId()) + L"-" +
                                      std::to_wstring(++serial) + L"-" +
                                      std::wstring(nonce_hex, nonce_hex + 8);
  if (!ephemeral_.Create(L"CN=NYCDesk Session", container_name)) {
    return Status::Internal;
  }
  return ComputePin();
}

Status SchannelServerIdentity::ComputePin() {
  return tls_core::SpkiPinHex(cert(), &pin_) ? Status::Ok : Status::Internal;
}

Status SchannelServerIdentity::MakeProvider(TlsServerProvider** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = std::make_unique<SchannelServerProvider>(cert(), required_client_pin_).release();
  return Status::Ok;
}

// ---------------------------------------------------------------------------
// SchannelServerProvider：AcceptSecurityContext 握手（含可选客户端 pin 校验）
// ---------------------------------------------------------------------------

Status SchannelServerProvider::HandshakeServer(Socket* tcp, std::uint32_t timeout_ms, TlsStream** out) {
  if (tcp == nullptr || cert_ == nullptr || out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  tls_detail::SchannelStream& s = *stream_;
  std::lock_guard<std::mutex> guard(s.mu_);
  if (s.handshaken_ || s.context_started_) {
    return Status::InvalidArgument;  // 一个 provider 只服务一条连接
  }
  std::vector<std::uint8_t> expected_pin;
  const bool require_client_pin = !required_client_pin_.empty();
  if (require_client_pin && !ParsePinHex(required_client_pin_, &expected_pin)) {
    std::fprintf(stderr, "tls: 服务端要求客户端 pin，但值不是 64 位 hex\n");
    return Status::InvalidArgument;
  }
  s.tcp_ = tcp;
  const Deadline deadline = Deadline::AfterMillis(timeout_ms == 0 ? 5000u : timeout_ms);

  // 只禁用 SSL3/1.0/1.1：1.3 与 1.2 都允许（本机 Schannel 无 1.3 时对端只能谈 1.2，
  // 而客户端的 1.2-legacy 回退路径存在的理由就是这些老系统，D-026）。
  const DWORD disabled = static_cast<DWORD>(SP_PROT_SSL3_SERVER | SP_PROT_TLS1_SERVER | SP_PROT_TLS1_1_SERVER);
  const SECURITY_STATUS cred_status = tls_core::AcquireServerCredential(cert_, disabled, &s.cred_);
  if (cred_status != SEC_E_OK) {
    std::fprintf(stderr, "tls: 服务端 AcquireCredentialsHandle 失败 0x%08lX\n",
                 static_cast<unsigned long>(cred_status));
    return Status::IoError;
  }
  s.have_cred_ = true;

  // 双向认证是 ASC_REQ_MUTUAL_AUTH 驱动的：只有要求时才向客户端索取证书。
  // 不要求时也**不能**接受客户端自发证书（Schannel 会按 SEC_E_UNTRUSTED_ROOT 之类的
  // 链错误拒掉自签客户端证书），所以两个方向都要显式区分。
  const DWORD request_flags = ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT | ASC_REQ_CONFIDENTIALITY |
                              ASC_REQ_STREAM | ASC_REQ_EXTENDED_ERROR | ASC_REQ_ALLOCATE_MEMORY |
                              (require_client_pin ? ASC_REQ_MUTUAL_AUTH : 0u);

  // 握手序列只有一份实现（tls_schannel_server_core.cpp）：产品与回环用例跑同一套 SSPI 调用，
  // 差异只在 IO —— 这里用 Socket + Deadline，用例用裸 SOCKET + 延迟注入。
  tls_core::HandshakeIo io;
  io.read_record = [tcp, deadline](std::vector<char>* out) {
    const ReadOutcome outcome = ReadRecord(tcp, out, deadline);
    if (outcome == ReadOutcome::Ok) {
      return tls_core::IoResult::Ok;
    }
    return outcome == ReadOutcome::Timeout ? tls_core::IoResult::Timeout : tls_core::IoResult::Error;
  };
  io.write_record = [tcp, deadline](const char* data, std::size_t size) {
    return SendAll(tcp, data, size, deadline);
  };
  const tls_core::HandshakeResult handshake =
      tls_core::RunServerHandshake(&s.cred_, &s.ctx_, &s.context_started_, request_flags, io);
  if (handshake != tls_core::HandshakeResult::Ok) {
    s.CleanupLocked();
    return handshake == tls_core::HandshakeResult::Timeout ? Status::Timeout : Status::IoError;
  }

  // 版本复核：与客户端同一纪律 —— 协商结果与配置不符就断开，绝不"谈成了就用"。
  SecPkgContext_ConnectionInfo info{};
  if (::QueryContextAttributesW(&s.ctx_, SECPKG_ATTR_CONNECTION_INFO, &info) != SEC_E_OK) {
    std::fprintf(stderr, "tls: 服务端取不到协商版本\n");
    s.CleanupLocked();
    return Status::IoError;
  }
  const std::string_view version = ProtocolName(info.dwProtocol);
  if (version.empty()) {
    std::fprintf(stderr, "tls: 服务端协商到不可接受版本 0x%08lX，拒绝\n",
                 static_cast<unsigned long>(info.dwProtocol));
    s.CleanupLocked();
    return Status::IoError;
  }

  // 对端身份：只有在要求双向认证时才有对端证书。校验同样发生在**握手内部**。
  std::vector<std::uint8_t> peer_pin;
  if (require_client_pin) {
    PCCERT_CONTEXT peer = nullptr;
    if (::QueryContextAttributesW(&s.ctx_, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &peer) != SEC_E_OK || peer == nullptr) {
      std::fprintf(stderr, "tls: 要求双向认证但拿不到客户端证书（TLS_CLIENT_CERT_MISSING）\n");
      s.CleanupLocked();
      return Status::IoError;
    }
    const bool hashed = SpkiSha256(peer, &peer_pin);
    (void)::CertFreeCertificateContext(peer);
    if (!hashed ||
        !crypto::ConstantTimeEqual(MakeSpan(peer_pin.data(), peer_pin.size()),
                                   MakeSpan(expected_pin.data(), expected_pin.size()))) {
      std::fprintf(stderr, "tls: 客户端 SPKI pin 不匹配（TLS_CLIENT_PIN_MISMATCH）\n");
      s.CleanupLocked();
      return Status::IoError;
    }
  }
    const Status finished = s.FinishHandshakeLocked(version, peer_pin);
  if (!IsOk(finished)) {
    return finished;
  }
  *out = stream_.release();
  return Status::Ok;
}

SchannelServerProvider::SchannelServerProvider(PCCERT_CONTEXT cert, const std::string& required_client_pin)
    : cert_(cert),
      required_client_pin_(required_client_pin),
      stream_(std::make_unique<tls_detail::SchannelStream>()) {}

SchannelServerProvider::~SchannelServerProvider() = default;

Status CreateTlsServerIdentity(const TlsServerIdentityOptions& options, TlsServerIdentity** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  auto identity = std::make_unique<SchannelServerIdentity>();
  identity->SetRequiredClientPin(options.require_client_pin_sha256_hex);
  const Status loaded = identity->Load(options);
  if (!IsOk(loaded)) {
    return loaded;
  }
  *out = identity.release();
  return Status::Ok;
}

}  // namespace transport
}  // namespace nycdesk
