// TLS 会话通道的**服务端**（Windows Schannel）：服务端凭据、AcceptSecurityContext 握手、
// 可选的双向认证（校验客户端证书的 SPKI pin）。
//
// 为什么必须补这一半：客户端 TLS 早就有了（tls_schannel.cpp），但被控端从来没有 TLS 服务端，
// 于是 `--tls-pin` 只保护到信令那一段；之后屏幕内容与键鼠走的是明文 TCP（本次修复的缺口）。
//
// 身份来源（见 TlsServerIdentityOptions）：
//   * 持久身份文件（stored）：PKCS#12 文件是身份的真相，私钥容器是它在用户 KSP 里的落点。
//     容器名来自 PFX 的 friendlyName（建身份时生成一次，之后每次导入同名复用），
//     跨重启复用、**不随进程退出删除** —— 删了它，另一个正在用同一身份文件的宿主
//     每条新握手都会 AcquireCredentialsHandle 0x8009030D（2026-12-30 生产事故）。
//   * 部署 PFX：读 PKCS#12 证书+私钥，**私钥不落仓库、也不由本进程生成**。按次导入的
//     容器随身份对象析构清理（N-09，避免用户 KSP 每启动一次多一个容器）。
//   * 进程内自签：面向开发/自动化。用 CNG 建一个按进程号唯一的持久密钥容器，
//     证书结构用 CryptoAPI 模板编码、签名走 NCryptSignHash，析构时删容器。
//     为什么必须"持久命名容器"：Schannel 服务端凭据只认 CERT_KEY_PROV_INFO 指向的容器，
//     临时 CNG 句柄（CERT_KEY_CONTEXT）与 PKCS12_NO_PERSIST_KEY 都被拒绝为
//     SEC_E_NO_CREDENTIALS（W1.6b 实测）；这也意味着 PFX 导入必须让系统落一份关键容器。
//
// 版本纪律与客户端同口径：SCH_CREDENTIALS(v5) + 禁掉 SSL3/1.0/1.1；1.3 优先、1.2-legacy
// 允许（与客户端 D-026 回退同口径）。握手后复核 dwProtocol，不符即断。
// SCH_CRED_DISABLE_RECONNECTS 让服务端不发 post-handshake NewSessionTicket ——
// Windows Schannel 客户端处理不了它（0x80090317），而我们的客户端就是 Schannel。

#include <windows.h>

#include <bcrypt.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "tls_schannel_server.hpp"

#include "key_container.hpp"
#include "nycdesk/common/hex.hpp"
#include "nycdesk/transport/stored_identity_file.hpp"
#include "tls_schannel_server_core.hpp"
#include "tls_schannel_stream.hpp"
#include "win_text.hpp"

namespace nycdesk {
namespace transport {
namespace {

using tls_detail::ParsePinHex;
using tls_detail::ProtocolName;
using tls_detail::ReadOutcome;
using tls_detail::ReadRecord;
using tls_detail::SendAll;
using tls_detail::SpkiSha256;

// 凭据失效时的现场：证书的密钥容器名 + 私钥还能不能拿到。
//
// 为什么需要：现场（2026-12-21）只有一行 `AcquireCredentialsHandle 失败 0x8009030D`
// （SEC_E_UNKNOWN_CREDENTIALS，不是 SEC_E_NO_CREDENTIALS 0x8009030E），分不清是「容器没了」
// 「私钥句柄失效」还是「上下文坏了」——三种原因的修法完全不同。
// 这一行把容器名与私钥可达性一起打出来，下一次现场就能直接归因。
void LogCredentialDiagnosis(PCCERT_CONTEXT cert) {
  if (cert == nullptr) {
    std::fprintf(stderr, "tls: 凭据诊断 cert=null\n");
    return;
  }
  const wchar_t* container = L"-";
  DWORD size = 0;
  std::vector<BYTE> buffer;
  if (::CertGetCertificateContextProperty(cert, CERT_KEY_PROV_INFO_PROP_ID, nullptr, &size) &&
      size > 0) {
    buffer.resize(size);
    if (::CertGetCertificateContextProperty(cert, CERT_KEY_PROV_INFO_PROP_ID, buffer.data(), &size)) {
      const auto* info = reinterpret_cast<const CRYPT_KEY_PROV_INFO*>(buffer.data());
      if (info->pwszContainerName != nullptr) {
        container = info->pwszContainerName;
      }
    }
  }
  HCRYPTPROV_OR_NCRYPT_KEY_HANDLE key = 0;
  DWORD key_spec = 0;
  BOOL free_key = FALSE;
  const BOOL have_key = ::CryptAcquireCertificatePrivateKey(
      cert, CRYPT_ACQUIRE_SILENT_FLAG | CRYPT_ACQUIRE_ONLY_NCRYPT_KEY_FLAG, nullptr, &key,
      &key_spec, &free_key);
  const DWORD key_error = have_key != FALSE ? 0 : ::GetLastError();
  if (have_key != FALSE && free_key != FALSE) {
    (void)::NCryptFreeObject(key);
  }
  std::fprintf(stderr,
               "tls: 凭据诊断 cert=%p container=\"%ls\" private_key=%d key_err=0x%08lX\n",
               static_cast<const void*>(cert), container, have_key != FALSE ? 1 : 0,
               static_cast<unsigned long>(key_error));
}

// PFX（PKCS#12）→ 证书上下文。**不加** PKCS12_NO_PERSIST_KEY：不给系统落关键容器时
// Schannel 直接 SEC_E_NO_CREDENTIALS（实测），所以这里的私钥会被 CNG 持久化到用户 key store；
// 容器名通过 out_container 带回。持久身份导入时带 PKCS12_ALLOW_OVERWRITE_KEY：同名容器
// 已存在就覆盖复用，而不是另建一个随机 GUID 容器（每次启动都会多一个容器，且进程退出
// 删哪个都会误伤别人 —— 2026-12-30 事故）。
bool LoadCertificateFromPfx(const std::string& path, const std::string& password, PCCERT_CONTEXT* out_cert,
                            std::wstring* out_container, DWORD import_flags = CRYPT_USER_KEYSET | CRYPT_EXPORTABLE) {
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
  HCERTSTORE store = ::PFXImportCertStore(&pfx, win::WideFromUtf8(password).c_str(), import_flags);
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
      // **必须复制一份**：CertEnumCertificatesInStore 交出来的上下文归 store 所有，
      // CertCloseStore 会把它一起释放。以前这里直接把枚举结果交出去再关 store，
      // 于是 pfx_cert_ 从那一刻起就是悬垂指针 —— 内存没被复用时
      // AcquireCredentialsHandle 还能成功，被复用之后就是
      // SEC_E_UNKNOWN_CREDENTIALS(0x8009030D)。现场表现正是「宿主启动后 5~41 分钟突然
      // 连不上、重启即恢复」，而同一时刻 openssl 直连是好的（它走另一条取证书的路）。
      *out_cert = ::CertDuplicateCertificateContext(found);
      break;
    }
  }
  if (*out_cert == nullptr) {
    std::fprintf(stderr, "tls: PFX 里没有带私钥的证书\n");
    ::CertCloseStore(store, 0);
    return false;
  }
  // 关 store 之前上下文已经复制过（见上面 CertDuplicateCertificateContext），
  // 所以这里关掉 store 不会带走 out_cert。
  ::CertCloseStore(store, 0);
  return true;
}


}  // namespace

// ---------------------------------------------------------------------------
// SchannelServerIdentity：证书/容器生命周期 + 每条连接派生 provider
// ---------------------------------------------------------------------------

SchannelServerIdentity::~SchannelServerIdentity() {
  // 证书上下文归这里。持久身份（stored）的密钥容器属于身份文件，**不在这里删**：
  // 同名容器可能正被另一个宿主进程使用（重启重叠时旧进程析构会删掉新进程正在用的容器，
  // 之后每条握手 0x8009030D）。只有部署 PFX 按次导入的容器才随身份对象清理（N-09）。
  if (pfx_cert_ != nullptr) {
    (void)::CertFreeCertificateContext(pfx_cert_);
    pfx_cert_ = nullptr;
  }
  for (PCCERT_CONTEXT retired : retired_certs_) {
    if (retired != nullptr) {
      (void)::CertFreeCertificateContext(retired);
    }
  }
  retired_certs_.clear();
  if (!persistent_container_) {
    (void)platform::DeleteKeyContainer(pfx_container_);
  }
  pfx_container_.clear();
}

namespace {

// 进程内唯一容器名：pid + 计数器 + 随机后缀。随机后缀不是洁癖 —— CNG 容器是每用户
// 持久的，被强杀（TerminateProcess / 崩溃）时析构不执行，残留容器与后来某次运行的
// (pid, serial) 撞上会报 NTE_PERM(0x80090010)，看起来像"证书逻辑坏了"。
std::wstring MakeEphemeralContainerName() {
  static std::uint32_t serial = 0;
  std::uint32_t nonce = 0;
  if (::BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&nonce), sizeof(nonce),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
    nonce = static_cast<std::uint32_t>(::GetTickCount64());
  }
  char nonce_hex[16] = {0};
  std::snprintf(nonce_hex, sizeof(nonce_hex), "%08lx", static_cast<unsigned long>(nonce));
  return L"NYCDeskSession-" + std::to_wstring(::GetCurrentProcessId()) + L"-" +
         std::to_wstring(++serial) + L"-" + std::wstring(nonce_hex, nonce_hex + 8);
}

}  // namespace

Status SchannelServerIdentity::Load(const TlsServerIdentityOptions& options,
                                     TlsServerIdentityInfo* info) {
  if (!options.pfx_path.empty()) {
    std::wstring container;
    // 记住来源：凭据失效时 ReimportCertificate 要重新导入同一份 PFX。
    pfx_path_ = options.pfx_path;
    pfx_password_ = options.pfx_password;
    pfx_flags_ = CRYPT_USER_KEYSET | CRYPT_EXPORTABLE;
    persistent_container_ = false;
    if (!LoadCertificateFromPfx(options.pfx_path, options.pfx_password, &pfx_cert_, &container,
                                pfx_flags_)) {
      if (info != nullptr) {
        info->error = "读取 PFX 失败：" + options.pfx_path + "（密码错或文件不是 PKCS#12）";
      }
      return Status::InvalidArgument;
    }
    pfx_container_ = container;
    return ComputePin();
  }
  if (!options.stored_identity_path.empty()) {
    // 持久身份：一个 PKCS#12 文件装下证书与私钥（NYCD-171）。
    // 首次（文件不存在）生成一次并落盘；之后每次启动从同一个文件导入 —— 证书不变，
    // SPKI pin 就不变，主控端的 TOFU 判据才可能成立。
    const std::string pfx_path = StoredIdentityPath(options.stored_identity_path);
    bool created = false;
    if (!StoredIdentityFileExists(pfx_path)) {
      tls_core::EphemeralIdentity generated;
      if (!generated.Create(L"CN=NYCDesk Host", MakeEphemeralContainerName(), 3650) ||
          !tls_core::ExportIdentityPfx(generated.certificate(), pfx_path)) {
        if (info != nullptr) {
          info->error = "生成或落盘会话身份失败（" + pfx_path + "）；检查目录权限后重启";
        }
        return Status::IoError;
      }
      created = true;
    }
    std::wstring container;
    pfx_path_ = pfx_path;
    pfx_password_.clear();
    // 容器名在 PFX 的 friendlyName 里（首次建身份时生成），是身份的固定落点：
    // 同名容器已存在就覆盖复用（不另建随机 GUID 容器），进程退出也不删 ——
    // 其它宿主进程可能正用着它（2026-12-30 事故）。
    pfx_flags_ = PKCS12_ALLOW_OVERWRITE_KEY;
    persistent_container_ = true;
    if (!LoadCertificateFromPfx(pfx_path, "", &pfx_cert_, &container, pfx_flags_)) {
      if (info != nullptr) {
        // 坏文件**不重建**：静默重建等于悄悄换身份，主控端会按 TOFU 拒绝连接。
        info->error = "会话身份文件不可用（" + pfx_path +
                      "）：损坏或不是 PKCS#12；备份后删掉它重启才会生成新身份（主控端需重新确认指纹）";
      }
      return Status::InvalidArgument;
    }
    pfx_container_ = container;
    if (info != nullptr) {
      info->created_first_time = created;
      info->identity_file = pfx_path;
    }
    return ComputePin();
  }
  if (!ephemeral_.Create(L"CN=NYCDesk Session", MakeEphemeralContainerName())) {
    return Status::Internal;
  }
  return ComputePin();
}

PCCERT_CONTEXT SchannelServerIdentity::certificate() const {
  std::lock_guard<std::mutex> lock(cert_mu_);
  return cert();
}

PCCERT_CONTEXT SchannelServerIdentity::ReimportCertificate() {
  std::lock_guard<std::mutex> lock(cert_mu_);
  if (pfx_path_.empty()) {
    std::fprintf(stderr, "tls: 无法重新导入证书：进程内自签身份没有持久来源\n");
    return nullptr;
  }
  PCCERT_CONTEXT fresh = nullptr;
  std::wstring container;
  if (!LoadCertificateFromPfx(pfx_path_, pfx_password_, &fresh, &container, pfx_flags_)) {
    return nullptr;  // LoadCertificateFromPfx 已打印具体原因
  }
  if (pfx_cert_ != nullptr) {
    // 旧上下文不立即释放：其它 provider 可能还握着旧指针（并发握手），身份析构时统一释放。
    retired_certs_.push_back(pfx_cert_);
  }
  if (!persistent_container_ && !pfx_container_.empty() && pfx_container_ != container) {
    (void)platform::DeleteKeyContainer(pfx_container_);
  }
  pfx_container_ = container;
  pfx_cert_ = fresh;
  return pfx_cert_;
}

Status SchannelServerIdentity::ComputePin() {
  return tls_core::SpkiPinHex(cert(), &pin_) ? Status::Ok : Status::Internal;
}

Status SchannelServerIdentity::MakeProvider(TlsServerProvider** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  PCCERT_CONTEXT cert_now = nullptr;
  {
    std::lock_guard<std::mutex> lock(cert_mu_);
    cert_now = cert();
  }
  *out = std::make_unique<SchannelServerProvider>(cert_now, required_client_pin_, this).release();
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
  SECURITY_STATUS cred_status = tls_core::AcquireServerCredential(cert_, disabled, &s.cred_);
  // 容器不在（或私钥不可用）时 Schannel 返回的是 SEC_E_UNKNOWN_CREDENTIALS(0x8009030D)，
  // 不是 SEC_E_NO_CREDENTIALS(0x8009030E)。旧判断只认后者，于是自愈分支从未触发过
  // （2026-12-30 现场 0x8009030D + key_err=0x80090016 时没有任何重新导入日志）。
  if ((cred_status == SEC_E_UNKNOWN_CREDENTIALS || cred_status == SEC_E_NO_CREDENTIALS) &&
      identity_ != nullptr) {
    // 自愈：重新导入同一份 PFX，按原容器名把容器补回来再试一次。
    const PCCERT_CONTEXT refreshed = identity_->ReimportCertificate();
    if (refreshed != nullptr) {
      cert_ = refreshed;
      std::fprintf(stderr, "tls: 证书上下文已重新导入，重试 AcquireCredentialsHandle\n");
      cred_status = tls_core::AcquireServerCredential(cert_, disabled, &s.cred_);
    } else {
      std::fprintf(stderr, "tls: 凭据自愈失败（重新导入证书未成功），本次握手无法继续\n");
    }
  }
  if (cred_status != SEC_E_OK) {
    std::fprintf(stderr, "tls: 服务端 AcquireCredentialsHandle 失败 0x%08lX\n",
                 static_cast<unsigned long>(cred_status));
    LogCredentialDiagnosis(cert_);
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

SchannelServerProvider::SchannelServerProvider(PCCERT_CONTEXT cert,
                                               const std::string& required_client_pin,
                                               SchannelServerIdentity* identity)
    : cert_(cert),
      identity_(identity),
      required_client_pin_(required_client_pin),
      stream_(std::make_unique<tls_detail::SchannelStream>()) {}

SchannelServerProvider::~SchannelServerProvider() = default;

Status CreateTlsServerIdentity(const TlsServerIdentityOptions& options, TlsServerIdentity** out,
                                TlsServerIdentityInfo* info) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (info != nullptr) {
    *info = TlsServerIdentityInfo();
  }
  // 非空即要求双向认证：非法值必须在建身份时就拒，不能拖到每条握手都失败
  // （旧行为是启动正常、连接全挂）。空串仍表示「不要求客户端证书」——CLI 层已不让
  // `--tls-client-pin ""` 走到这里（NYCD-351 N-04），FFI 的空指针/空串契约保持原样。
  if (!options.require_client_pin_sha256_hex.empty() &&
      !IsSha256PinHex(options.require_client_pin_sha256_hex)) {
    std::fprintf(stderr, "tls: 服务端要求客户端 pin，但值不是 64 位 hex\n");
    return Status::InvalidArgument;
  }
  auto identity = std::make_unique<SchannelServerIdentity>();
  identity->SetRequiredClientPin(LowercaseAscii(options.require_client_pin_sha256_hex));
  const Status loaded = identity->Load(options, info);
  if (!IsOk(loaded)) {
    return loaded;
  }
  *out = identity.release();
  return Status::Ok;
}

Status DeleteStoredTlsIdentity(const std::string& base_path, std::string* error) {
  // 持久身份的密钥容器与身份文件同寿命：重置时两者一起删（tls_provider.hpp 的契约）。
  // 容器名在 PFX 的 friendlyName 里；带 ALLOW_OVERWRITE_KEY 导入只为取回容器名，
  // 已存在就复用、不存在就建出来再删，净效果为零。
  const std::string path = StoredIdentityPath(base_path);
  if (!path.empty() && StoredIdentityFileExists(path)) {
    PCCERT_CONTEXT cert = nullptr;
    std::wstring container;
    if (LoadCertificateFromPfx(path, "", &cert, &container, PKCS12_ALLOW_OVERWRITE_KEY)) {
      if (cert != nullptr) {
        (void)::CertFreeCertificateContext(cert);
      }
      if (!container.empty()) {
        (void)platform::DeleteKeyContainer(container);
      }
    }
  }
  return DeleteStoredIdentityFile(base_path, error);
}

}  // namespace transport
}  // namespace nycdesk
