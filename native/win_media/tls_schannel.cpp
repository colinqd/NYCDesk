// TLS 客户端传输实现（Windows Schannel/SSPI）：1.3 优先，旧 Schannel 回退 1.2-legacy。
//
// 本文件实现两个契约（W1.4 拆分，均声明在 common）：
//   1. `transport/tls_provider.hpp` 的 `TlsProvider` —— 握手 / 加密流 / 协商版本 / 对端 SPKI pin；
//      以及平台工厂 `CreateTlsProvider`。记录层本身在 tls_schannel_stream.hpp（与服务器共用）。
//   2. `transport/tls.hpp` 的 `DialTls` —— 建 TCP + 建 provider + 握手 + 交出 TlsSocket 的便捷函数。
// 拆分的意义：会话层只认识 `TlsSocket`（本身是 Socket），Linux/Android 换实现时不用改会话层。
//
// 与 tests/spike/tls_lib/schannel_client_tls13.cpp 的关系：本文件是它的产品化版本，
// 但**不接受**"跳过证书校验"：spike 用 SCH_CRED_MANUAL_CRED_VALIDATION 只是为了跑通，
// 这里保留 MANUAL_VALIDATION 以支持自签开发证书，同时**必须**在握手内部自己做
// SPKI SHA-256 pin 校验（没有合法 pin 就握手失败）。这样自签场景不必关校验，
// 生产场景仍可把叶子公钥固定住。
//
// 版本强制的两个落点（两条路径都必须走，报告里引用这两处）：
//   1. 凭据构造：
//      Win11（build >= 22000）首选 SCH_CREDENTIALS(v5) + grbitDisabledProtocols 禁掉 1.2
//      及以下（= 只许 1.3）；仅当 AcquireCredentialsHandle 返回 0x80090331/0x8009030E
//      （Win11 上 TLS 1.3 被策略关闭）时，才用 SCHANNEL_CRED + SP_PROT_TLS1_2_CLIENT +
//      SCH_USE_STRONG_CRYPTO 重试（D-026）。
//      Win11 上 1.3 握手失败（对端只支持 1.2，如 Win10 宿主）时，DialTls 换一条新 TCP
//      用 1.2-legacy 重试一次；1.3 路径本身仍拒绝降级（modern credential 禁掉 1.2 及以下）。
//      Win10 及更早（build < 22000）直接走 1.2-legacy：Win10 22H2 上 SCH_CREDENTIALS(v5)
//      的 AcquireCredentialsHandle 会成功，但 Schannel 实际只能谈 TLS 1.2（NYCD-427）。
//   2. 握手后复核：QueryContextAttributes(CONNECTION_INFO) 的 dwProtocol 必须等于
//      该路径的预期版本（1.3 → SP_PROT_TLS1_3_CLIENT；legacy → SP_PROT_TLS1_2_CLIENT），
//      否则断开。
//
// 记录层 I/O 全部走 `transport::Socket`（而不是裸 SOCKET）：这样握手/解密循环可以用
// 内存 FakeSocket 单测，平台之间也不会各写一套 select。所有等待共享同一个 `Deadline`。

#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "tls_schannel_issuer.hpp"
#include "tls_schannel_policy.hpp"
#include "tls_schannel_stream.hpp"

// MinGW 的 sspi/schannel 头没有这两个成员（SDK 的 minschannel.h 才有）。
// 值取自 SDK：0x5F 返回对端**出示**的证书链原始 DER，0x67 返回本机补全后的链上下文。
// 只用 0x5F：需要的是"对端到底发了什么"，而不是"本机能不能补出整条链"。
#ifndef SECPKG_ATTR_REMOTE_CERTIFICATES
#define SECPKG_ATTR_REMOTE_CERTIFICATES 0x5F
struct SecPkgContext_Certificates {
  DWORD cCertificates;
  DWORD cbCertificateChain;
  PBYTE pbCertificateChain;
};
#endif

// 0x75：串行化后的对端证书链（CERT_BLOB 形态）。MinGW 的头里也没有这几个名字。
// 实测它是**唯一**在手动校验凭据下可用的"对端出示了什么"入口，见 CollectPresentedCertificates。
constexpr DWORD kSerializedRemoteCertContext = 0x75;
struct SECPKG_ATTR_SERIALIZED_REMOTE_CERT_CONTEXT_BLOB {
  DWORD cbData;
  PBYTE pbData;
};

namespace nycdesk {
namespace transport {
namespace {

using tls_detail::ParsePinHex;
using tls_detail::SchannelStream;
using tls_detail::SpkiSha256;
using tls_detail::ReadRecord;
using tls_detail::ReadOutcome;
using tls_detail::SendAll;

// 读一段 DER SEQUENCE 的总长度（含首字节与长度字节本身）。证书必然是 SEQUENCE。
// 手写这几行而不是"逐个长度试探"：试探法要在截断的 DER 上依赖 API 的拒绝行为，
// 而这条路径失败时的表现是"链看起来不完整"，排查成本极高。
bool DerSequenceLength(const BYTE* data, std::size_t available, std::size_t* total) {
  if (available < 2 || data[0] != 0x30) {
    return false;
  }
  const BYTE first = data[1];
  if ((first & 0x80) == 0) {
    *total = 2u + first;
    return *total <= available;
  }
  const std::size_t count = first & 0x7Fu;
  if (count == 0 || count > 4 || available < 2 + count) {
    return false;
  }
  std::size_t length = 0;
  for (std::size_t i = 0; i < count; ++i) {
    length = (length << 8) | data[2 + i];
  }
  *total = 2 + count + length;
  return *total <= available;
}

// 从一段字节里收集所有能解析成 X.509 证书的片段（顺序不保证）。
//
// 为什么要"扫"而不是"顺序切"：Schannel 的串行化链（属性 0x75）在证书之间夹着
// 私有头（实测约 60 字节，含长度/类型字段），不是干净的 DER 拼接。扫描的安全性
// 由 CertCreateCertificateContext 自己保证——它要求整段恰好是一张合法证书，
// 随便一段垃圾字节过不了；即使万一撞上，后面还要"这张证书的签名能验出叶子"才算数。
void CollectCertificates(const BYTE* data, std::size_t size, std::vector<PCCERT_CONTEXT>* out) {
  std::size_t offset = 0;
  while (offset + 4 <= size) {
    std::size_t length = 0;
    if (data[offset] == 0x30 && DerSequenceLength(data + offset, size - offset, &length)) {
      PCCERT_CONTEXT cert = ::CertCreateCertificateContext(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                                           data + offset, static_cast<DWORD>(length));
      if (cert != nullptr) {
        out->push_back(cert);
        offset += length;
        continue;
      }
    }
    ++offset;
  }
}

// 两张证书的字节是否完全相同（候选可能就是叶子本身，见 FindPresentedIssuer 的跳过规则）。
bool SameCertificateBytes(PCCERT_CONTEXT a, PCCERT_CONTEXT b) {
  return a->cbCertEncoded == b->cbCertEncoded &&
         std::memcmp(a->pbCertEncoded, b->pbCertEncoded, b->cbCertEncoded) == 0;
}

// 候选是否「真的签发了 leaf」：Subject 名与 leaf 的 Issuer 名匹配（粗筛）+ 验签通过。
// 库枚举与随包字节两条降级来源共用同一份判据（NYCD-431）。
bool CandidateIssuedLeaf(PCCERT_CONTEXT leaf, PCCERT_CONTEXT candidate) {
  if (!::CertCompareCertificateName(X509_ASN_ENCODING, &candidate->pCertInfo->Subject,
                                    &leaf->pCertInfo->Issuer)) {
    return false;
  }
  // 第 1 个参数是 HCRYPTPROV_LEGACY（整数句柄），不是指针：传 0 = 用默认 CSP。
  return !SameCertificateBytes(candidate, leaf) &&
         ::CryptVerifyCertificateSignatureEx(0, X509_ASN_ENCODING, CRYPT_VERIFY_CERT_SIGN_SUBJECT_CERT,
                                             const_cast<CERT_CONTEXT*>(leaf),
                                             CRYPT_VERIFY_CERT_SIGN_ISSUER_CERT,
                                             const_cast<CERT_CONTEXT*>(candidate), 0,
                                             nullptr) != FALSE;
}

// 取对端**出示**的证书（含叶子与中间证书）。
//
// 两个属性都试，谁给数据就用谁 —— 这不是"两种方案并存"，而是实测出来的平台事实：
//   * 0x5F `SECPKG_ATTR_REMOTE_CERTIFICATES`：文档里"对端出示的链"的原始 DER 拼接；
//     实测在 Win11 24H2 + SCH_CRED_MANUAL_CRED_VALIDATION 凭据下不可用（返回非 SEC_E_OK）。
//   * 0x75 `SECPKG_ATTR_SERIALIZED_REMOTE_CERT_CONTEXT`：串行化链（带私有头），实测可用。
// 只认这两个里实际拿到的数据，**不**去查本机证书库补全（见 FindPresentedIssuer 的注释）。
// 两个属性的原始返回码经出参带出：1809 上两者都不可用（NYCD-431 现场），降级路径
// 需要拿它们做诊断证据。
Status CollectPresentedCertificates(PCtxtHandle context, std::vector<PCCERT_CONTEXT>* out,
                                    SECURITY_STATUS* rc_presented, SECURITY_STATUS* rc_serialized) {
  SecPkgContext_Certificates presented{};
  *rc_presented = ::QueryContextAttributesW(context, SECPKG_ATTR_REMOTE_CERTIFICATES, &presented);
  if (*rc_presented == SEC_E_OK &&
      presented.pbCertificateChain != nullptr && presented.cbCertificateChain != 0) {
    CollectCertificates(presented.pbCertificateChain, presented.cbCertificateChain, out);
    (void)::FreeContextBuffer(presented.pbCertificateChain);
    if (!out->empty()) {
      return Status::Ok;
    }
  }

  SECPKG_ATTR_SERIALIZED_REMOTE_CERT_CONTEXT_BLOB serialized{};
  *rc_serialized = ::QueryContextAttributesW(context, kSerializedRemoteCertContext, &serialized);
  if (*rc_serialized == SEC_E_OK &&
      serialized.pbData != nullptr && serialized.cbData != 0) {
    CollectCertificates(serialized.pbData, serialized.cbData, out);
    (void)::FreeContextBuffer(serialized.pbData);
  }
  if (out->empty()) {
    return Status::IoError;
  }
  return Status::Ok;
}

// 从对端实际出示的证书里找出签发叶子的那张 CA（钉中间 CA 的对象）。
//
// 只看对端发来的证书，不查本机证书库：生产链是「离线根 → 中间 CA → 叶子」，
// 客户端钉中间 CA，根只存在于服务器与签发机上。若让 CertGetCertificateChain 在本机
// 补全，那么"服务端没配链"在恰好装有中间 CA 的机器上会通过、在别的机器上又失败——
// 这种依赖本机证书库的通过是假绿，也正是把 pin 从叶子切到中间 CA 之后最常见的失效。
//
// 例外（NYCD-431）：1809 的 1.2-legacy 凭据下 0x5F/0x75 都拿不到出示链（服务端侧已
// 实证发了完整链，是旧 Schannel 不给出口）。此时降级为在本机证书库里找签发者——
// Windows 会把握手时对端出示的中间证书缓存进 CurrentUser\CA，所以"本机有"是常态；
// 找不到仍是 ChainIncomplete（fail-closed，绝不退回比对叶子）。Win11 正常路径不动。
Status FindPresentedIssuer(PCtxtHandle context, PCCERT_CONTEXT leaf, PCCERT_CONTEXT* issuer) {
  std::vector<PCCERT_CONTEXT> presented;
  SECURITY_STATUS rc_presented = 0;
  SECURITY_STATUS rc_serialized = 0;
  const Status collected =
      CollectPresentedCertificates(context, &presented, &rc_presented, &rc_serialized);
  Status result = collected;
  if (IsOk(collected)) {
    result = Status::ChainIncomplete;
    for (PCCERT_CONTEXT candidate : presented) {
      // 第 1 个参数是 HCRYPTPROV_LEGACY（整数句柄），不是指针：传 0 = 用默认 CSP。
      const BOOL signed_by =
          !SameCertificateBytes(candidate, leaf) &&
          ::CryptVerifyCertificateSignatureEx(0, X509_ASN_ENCODING, CRYPT_VERIFY_CERT_SIGN_SUBJECT_CERT,
                                              const_cast<CERT_CONTEXT*>(leaf),
                                              CRYPT_VERIFY_CERT_SIGN_ISSUER_CERT,
                                              const_cast<CERT_CONTEXT*>(candidate), 0, nullptr);
      if (signed_by) {
        *issuer = ::CertDuplicateCertificateContext(candidate);
        result = Status::Ok;
        break;
      }
    }
  } else {
    std::fprintf(stderr, "tls: 0x5F/0x75 均不可用（0x%08lX/0x%08lX），降级：随包 CA → 本机 CA 库\n",
                 static_cast<unsigned long>(rc_presented), static_cast<unsigned long>(rc_serialized));
    result = FindIssuerFromFallbackSources(leaf, issuer);
  }
  for (PCCERT_CONTEXT candidate : presented) {
    (void)::CertFreeCertificateContext(candidate);
  }
  return result;
}

// 首选凭据：SCH_CREDENTIALS(v5) 只启用 TLS 1.3（1.2 及以下全在黑名单里）。
SECURITY_STATUS AcquireModernCredential(CredHandle* cred) {
  SCH_CREDENTIALS modern{};
  TLS_PARAMETERS tls_parameters{};
  modern.dwVersion = SCH_CREDENTIALS_VERSION;
  modern.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_SERVERNAME_CHECK;
  tls_parameters.grbitDisabledProtocols = tls_detail::kDisabledProtocols;
  modern.cTlsParameters = 1;
  modern.pTlsParameters = &tls_parameters;

  TimeStamp expiry{};
  return ::AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr,
                                     &modern, nullptr, nullptr, cred, &expiry);
}

// 回退凭据（D-026）：本机 Schannel 无 1.3 时只放开 TLS 1.2 客户端协议 + 强套件。
// 不开 1.0/1.1/SSL3，也不提供"任意版本"选项。
SECURITY_STATUS AcquireLegacyCredential(CredHandle* cred) {
  SCHANNEL_CRED legacy{};
  legacy.dwVersion = SCHANNEL_CRED_VERSION;
  legacy.grbitEnabledProtocols = SP_PROT_TLS1_2_CLIENT;
  legacy.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_SERVERNAME_CHECK |
                   SCH_USE_STRONG_CRYPTO;

  TimeStamp expiry{};
  return ::AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr,
                                     &legacy, nullptr, nullptr, cred, &expiry);
}

// 握手循环。错误按 Timeout / IoError 区分，由调用方给出不同诊断。
Status RunHandshake(Socket* tcp, CredHandle* cred, CtxtHandle* ctx, std::vector<char>* pending,
                    const wchar_t* target_name, Deadline deadline) {
  const DWORD request_flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
                              ISC_REQ_EXTENDED_ERROR | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM |
                              ISC_REQ_MANUAL_CRED_VALIDATION;
  bool first_call = true;
  for (int iteration = 0; iteration < 64; ++iteration) {
    if (!first_call && pending->empty()) {
      const ReadOutcome outcome = ReadRecord(tcp, pending, deadline);
      if (outcome == ReadOutcome::Timeout) {
        std::fprintf(stderr, "tls: 握手读记录超时\n");
        return Status::Timeout;
      }
      if (outcome != ReadOutcome::Ok) {
        std::fprintf(stderr, "tls: 握手读记录失败（对端关闭或 socket error）\n");
        return Status::IoError;
      }
    }
    SecBuffer in_buffer{};
    in_buffer.BufferType = SECBUFFER_TOKEN;
    if (!pending->empty()) {
      in_buffer.pvBuffer = pending->data();
      in_buffer.cbBuffer = static_cast<unsigned long>(pending->size());
    }
    SecBufferDesc in_desc{SECBUFFER_VERSION, 1, &in_buffer};

    SecBuffer out_buffer{};
    out_buffer.BufferType = SECBUFFER_TOKEN;
    SecBufferDesc out_desc{SECBUFFER_VERSION, 1, &out_buffer};

    DWORD out_flags = 0;
    TimeStamp expiry{};
    const SECURITY_STATUS status =
        ::InitializeSecurityContextW(cred, first_call ? nullptr : ctx, const_cast<LPWSTR>(target_name),
                                     request_flags, 0, SECURITY_NATIVE_DREP, first_call ? nullptr : &in_desc,
                                     0, first_call ? ctx : nullptr, &out_desc, &out_flags, &expiry);
    first_call = false;

    if (out_buffer.pvBuffer != nullptr) {
      const bool sent =
          SendAll(tcp, static_cast<const char*>(out_buffer.pvBuffer), out_buffer.cbBuffer, deadline);
      ::FreeContextBuffer(out_buffer.pvBuffer);
      if (!sent) {
        return Status::IoError;
      }
    }
    if (status == SEC_E_OK) {
      pending->clear();
      return Status::Ok;
    }
    if (status == SEC_E_INCOMPLETE_MESSAGE) {
      // 精确读取下极少出现；真出现就再追加一条完整记录。
      std::vector<char> more;
      const ReadOutcome outcome = ReadRecord(tcp, &more, deadline);
      if (outcome == ReadOutcome::Timeout) {
        return Status::Timeout;
      }
      if (outcome != ReadOutcome::Ok) {
        return Status::IoError;
      }
      pending->insert(pending->end(), more.begin(), more.end());
      continue;
    }
    if (status == SEC_I_CONTINUE_NEEDED) {
      pending->clear();
      continue;
    }
    return Status::IoError;
  }
  return Status::IoError;
}

class SchannelTlsProvider final : public TlsProvider {
 public:
  explicit SchannelTlsProvider(bool force_legacy = false) : force_legacy_(force_legacy) {}
  ~SchannelTlsProvider() override { Close(); }

  // 本次握手实际走的是不是 1.2-legacy（含 Win11 上 1.3 凭据不可用时的内部回退）。
  // DialTls 据此决定失败后要不要换一条 TCP 用 1.2-legacy 重试。
  bool UsedLegacy() const { return used_legacy_; }

  Status Handshake(Socket* tcp, const char* target_name, std::string_view expected_spki_pin_sha256_hex,
                   PeerPinSubject pin_subject, std::uint32_t timeout_ms) override {
    if (tcp == nullptr || target_name == nullptr) {
      return Status::InvalidArgument;
    }
    std::lock_guard<std::mutex> guard(stream_->mu_);
    if (stream_->handshaken_) {
      return Status::InvalidArgument;  // 只允许握手一次，避免复用安全上下文
    }
    // 正式钉身份的模式必须有 pin；SRP / TOFU 观察模式必须为空 pin。
    // kIssuerCAObserved 仍会验证证书链中的签发关系，只是不比较预期指纹。
    std::vector<std::uint8_t> expected_pin;
    const bool pin_required = PeerPinRequiresExpectedValue(pin_subject);
    if (pin_required != !expected_spki_pin_sha256_hex.empty()) {
      std::fprintf(stderr, "tls: pin 口径与 pin 本身矛盾（钉身份时必须有 64 位 hex，不钉时必须为空）\n");
      return Status::InvalidArgument;
    }
    if (pin_required && !ParsePinHex(expected_spki_pin_sha256_hex, &expected_pin)) {
      std::fprintf(stderr, "tls: pin 必须是 64 位 hex（SPKI SHA-256），收到 %zu 字符\n",
                   expected_spki_pin_sha256_hex.size());
      return Status::InvalidArgument;
    }
    stream_->tcp_ = tcp;
    const std::uint32_t total_ms = timeout_ms == 0 ? 5000u : timeout_ms;
    const Deadline deadline = Deadline::AfterMillis(total_ms);

    // 版本落点 1：按 OS build 选凭据路径。Win10 22H2 上 SCH_CREDENTIALS(v5) 的
    // AcquireCredentialsHandle 会成功，但 Schannel 实际只能谈 TLS 1.2 —— 先试后判会
    // 协商到 1.2 再被版本复核拒绝（NYCD-427）。Win11（build >= 22000）才走 1.3-only；
    // Win10 及更早直接走 1.2-legacy（强套件 + pin）。
    const std::uint32_t windows_build = tls_detail::CurrentWindowsBuildNumber();
    bool legacy_tls12 = force_legacy_ || tls_detail::ShouldUseLegacyTls12ForBuild(windows_build);
    SECURITY_STATUS status = SEC_E_OK;
    if (legacy_tls12) {
      if (force_legacy_) {
        std::fprintf(stderr, "tls: 1.3 握手失败，回退 TLS 1.2-legacy 重试（强加密 + SPKI pin）\n");
      } else {
        std::fprintf(stderr,
                     "tls: Windows build %u（Win10/Server 2019 或取不到，< %u），"
                     "走 TLS 1.2-legacy 强加密，仍强制 SPKI pin\n",
                     static_cast<unsigned>(windows_build),
                     static_cast<unsigned>(tls_detail::kFirstWindows11Build));
      }
      status = AcquireLegacyCredential(&stream_->cred_);
    } else {
      status = AcquireModernCredential(&stream_->cred_);
      if (status == SEC_E_ALGORITHM_MISMATCH || status == SEC_E_NO_CREDENTIALS) {
        std::fprintf(stderr,
                     "tls: 本机 Schannel 无 TLS 1.3（0x%08lX，Win11 上 TLS 1.3 被策略关闭）；"
                     "回退 TLS 1.2 强加密，仍强制 SPKI pin\n",
                     static_cast<unsigned long>(status));
        legacy_tls12 = true;
        status = AcquireLegacyCredential(&stream_->cred_);
      }
    }
    used_legacy_ = legacy_tls12;
    if (status != SEC_E_OK) {
      std::fprintf(stderr, "tls: AcquireCredentialsHandle 失败 0x%08lX\n", static_cast<unsigned long>(status));
      return Status::IoError;
    }
    stream_->have_cred_ = true;

    const char* const mode = legacy_tls12 ? "1.2-legacy" : "1.3";
    wchar_t wide_target[128] = {0};
    if (::MultiByteToWideChar(CP_UTF8, 0, target_name, -1, wide_target,
                              static_cast<int>(sizeof(wide_target) / sizeof(wide_target[0]))) <= 0) {
      wide_target[0] = L'\0';
    }
    const Status handshake_status =
        RunHandshake(tcp, &stream_->cred_, &stream_->ctx_, &stream_->pending_, wide_target, deadline);
    // InitializeSecurityContext 的第一步就初始化了 ctx；后续任何失败都要配对 DeleteSecurityContext。
    stream_->context_started_ = true;
    if (!IsOk(handshake_status)) {
      std::fprintf(stderr, "tls: %s（mode=%s）\n", handshake_status == Status::Timeout ? "握手超时" : "握手失败",
                   mode);
      stream_->CleanupLocked();
      return handshake_status;
    }

    // 版本落点 2：协商结果复核。1.3 路径拒绝任何降级；1.2-legacy 路径只接受 1.2。
    // 配置被误读、或对端改走别的版本时，这里是唯一能阻止连接继续的地方。
    const DWORD expected_protocol = legacy_tls12 ? SP_PROT_TLS1_2_CLIENT : SP_PROT_TLS1_3_CLIENT;
    SecPkgContext_ConnectionInfo info{};
    if (::QueryContextAttributesW(&stream_->ctx_, SECPKG_ATTR_CONNECTION_INFO, &info) != SEC_E_OK ||
        info.dwProtocol != expected_protocol) {
      std::fprintf(stderr, "tls: 协商版本 0x%08lX 与预期（%s）不符，拒绝\n",
                   static_cast<unsigned long>(info.dwProtocol), legacy_tls12 ? "TLS 1.2" : "TLS 1.3");
      stream_->CleanupLocked();
      return Status::IoError;
    }

    // 身份：两条路径共用同一套 SPKI pin 校验（证书认证不因版本回退而放松）。
    // pin 不匹配必须在**握手内部**失败：调用方没有机会"忘了比较"。
    PCCERT_CONTEXT peer = nullptr;
    if (::QueryContextAttributesW(&stream_->ctx_, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &peer) != SEC_E_OK ||
        peer == nullptr) {
      std::fprintf(stderr, "tls: 取不到对端证书\n");
      stream_->CleanupLocked();
      return Status::IoError;
    }

    // 钉中间 CA 时先找签发者。找不到就是 ChainIncomplete，**不退回**校验叶子：
    // 退回会让"服务端 cert.pem 少一行链"变成看起来一切正常，而 pin 的意义已经在那一刻消失。
    PCCERT_CONTEXT issuer = nullptr;
    if (PeerPinUsesIssuerCA(pin_subject)) {
      const Status chain = FindPresentedIssuer(&stream_->ctx_, peer, &issuer);
      if (!IsOk(chain)) {
        (void)::CertFreeCertificateContext(peer);
        stream_->CleanupLocked();
        if (chain == Status::ChainIncomplete) {
          // 两种来源都说成「对端只发了叶子」会对 1809 撒谎（NYCD-431）：出示链取不到且
          // 本机库也没有签发者时，对端其实发了完整链。措辞只说事实，来源看上方的降级日志。
          std::fprintf(stderr, "tls: 拿不到签发叶子的中间 CA，pin 无从校验（TLS_CHAIN_INCOMPLETE）\n");
        }
        return chain;
      }
    }
    const PCCERT_CONTEXT pinned = issuer != nullptr ? issuer : peer;
    std::vector<std::uint8_t> actual_pin;
    const bool hashed = SpkiSha256(pinned, &actual_pin);
    if (issuer != nullptr) {
      (void)::CertFreeCertificateContext(issuer);
    }
    (void)::CertFreeCertificateContext(peer);
    if (!hashed) {
      stream_->CleanupLocked();
      return Status::IoError;
    }
    if (!pin_required) {
      // kNone 交给会话 SRP；kIssuerCAObserved 交给 TOFU 用户确认。两者都保留实际 SPKI，
      // 只有正式钉身份的模式才在这里做常量时间比较。
      return stream_->FinishHandshakeLocked(mode, actual_pin);
    }
    if (!crypto::ConstantTimeEqual(MakeSpan(actual_pin.data(), actual_pin.size()),
                                   MakeSpan(expected_pin.data(), expected_pin.size()))) {
      // 「对方是 X，你配置的是 Y」必须同时出现：错 pin 的用户唯一能做的就是把配置改成 X，
      // 只说「不匹配」等于让他自己想办法把指纹找出来（NYCD-118）。
      std::fprintf(stderr, "tls: SPKI pin 不匹配（TLS_PIN_MISMATCH，对象=%s）：对面是 %s，你配置的是 %s\n",
                   pin_subject == PeerPinSubject::kIssuerCA ? "中间CA" : "叶子",
                   tls_detail::HexFromBytes(actual_pin).c_str(),
                   std::string(expected_spki_pin_sha256_hex).c_str());
      // 失败路径保留实际指纹（直到 Close）：上层据此显示「对方是谁」。
      stream_->peer_pin_ = tls_detail::HexFromBytes(actual_pin);
      stream_->CleanupLocked();
      // 单独的状态码：上层要能把它与"网络断了"分开，否则 UI 只能报"连不上"。
      return Status::PinMismatch;
    }
    return stream_->FinishHandshakeLocked(mode, actual_pin);
  }

  Status Write(ByteSpan data) override { return stream_->Write(data); }
  // 会话热循环走这一条（SchannelStream 里写一部分就返回，剩下的留在出站缓冲）。
  Status WriteSome(ByteSpan data, std::size_t* written) override {
    return stream_->WriteSome(data, written);
  }
  Status Read(void* out, std::size_t cap, std::size_t* got) override { return stream_->Read(out, cap, got); }
  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    return stream_->SetTimeout(recv_ms, send_ms);
  }
  std::string_view NegotiatedVersion() const override { return stream_->NegotiatedVersion(); }
  std::string_view PeerPin() const override { return stream_->PeerPin(); }
  void Close() override { stream_->Close(); }

 private:
  bool force_legacy_{false};
  bool used_legacy_{false};
  // 流状态放在共用基类里；这里用 unique_ptr 是为了析构顺序明确（先释放安全上下文）。
  std::unique_ptr<SchannelStream> stream_{std::make_unique<SchannelStream>()};
};

}  // namespace

// 在给定证书库里找「确实签发了 leaf」的签发者（NYCD-431 降级路径的可单测核心）。
//
// 用枚举而不是 CertFindCertificateInStore：实测后者在内存库上按 prev 链取第二个
// 同名候选时直接 CRYPT_E_NOT_FOUND（0x80092004，scratch 验证），漏匹配会让"库里有
// 两张同名 CA 证书"这类真实场景静默变 ChainIncomplete。枚举全库逐个筛，代价可忽略
// （名字先筛，验签只对命中者做）。
Status FindIssuerInStore(HCERTSTORE store, PCCERT_CONTEXT leaf, PCCERT_CONTEXT* issuer) {
  if (store == nullptr || leaf == nullptr || issuer == nullptr) {
    return Status::InvalidArgument;
  }
  PCCERT_CONTEXT enumerated = nullptr;
  while ((enumerated = ::CertEnumCertificatesInStore(store, enumerated)) != nullptr) {
    if (!CandidateIssuedLeaf(leaf, enumerated)) {
      continue;
    }
    // 命中路径也必须显式释放 enumerated：枚举返回的 context 只有回传给下一次枚举才由
    // 枚举释放，CertCloseStore 不回收（NYCD-432）——漏了就是每次成功握手泄漏一个。
    PCCERT_CONTEXT duplicate = ::CertDuplicateCertificateContext(enumerated);
    (void)::CertFreeCertificateContext(enumerated);
    if (duplicate == nullptr) {
      // 复制失败宁可报错：交出去 nullptr 会让上层把叶子当 pin 对象，报成 PinMismatch
      // （身份错误）而不是 Internal（资源错误），把排查方向带偏。
      return Status::Internal;
    }
    *issuer = duplicate;
    return Status::Ok;
  }
  return Status::ChainIncomplete;
}

// 在给定字节里找「确实签发了 leaf」的证书（DER 拼接；随包 CA 与测试注入共用）。
// 找到 → Ok + duplicate context（调用方负责释放）；没有/解析不出/验不过 → ChainIncomplete。
Status FindIssuerInBytes(PCCERT_CONTEXT leaf, const BYTE* data, std::size_t size,
                         PCCERT_CONTEXT* issuer) {
  if (leaf == nullptr || issuer == nullptr || (data == nullptr && size != 0)) {
    return Status::InvalidArgument;
  }
  std::vector<PCCERT_CONTEXT> candidates;
  CollectCertificates(data, size, &candidates);
  Status result = Status::ChainIncomplete;
  for (PCCERT_CONTEXT candidate : candidates) {
    if (!CandidateIssuedLeaf(leaf, candidate)) {
      continue;
    }
    PCCERT_CONTEXT duplicate = ::CertDuplicateCertificateContext(candidate);
    if (duplicate == nullptr) {
      result = Status::Internal;  // 同 FindIssuerInStore：交空会让上层报错 PinMismatch
      break;
    }
    *issuer = duplicate;
    result = Status::Ok;
    break;
  }
  for (PCCERT_CONTEXT candidate : candidates) {
    (void)::CertFreeCertificateContext(candidate);
  }
  return result;
}

// 降级路径入口：本机证书库里找签发者。库顺序按命中概率（CurrentUser\CA 是 Windows
// 缓存对端出示中间证书的常态落点）；LocalMachine\ROOT 不查——生产链的根从不出示在
// 握手里，pin 的对象是中间 CA，"叶子直接由根签发"不是本修针对的部署。
Status FindIssuerFromLocalStores(PCCERT_CONTEXT leaf, PCCERT_CONTEXT* issuer) {
  struct StoreProbe {
    DWORD flags;
    const wchar_t* name;
  };
  const StoreProbe stores[] = {
      {CERT_SYSTEM_STORE_CURRENT_USER, L"CA"},
      {CERT_SYSTEM_STORE_LOCAL_MACHINE, L"CA"},
      {CERT_SYSTEM_STORE_CURRENT_USER, L"ROOT"},
  };
  for (const StoreProbe& probe : stores) {
    HCERTSTORE store = ::CertOpenStore(CERT_STORE_PROV_SYSTEM, 0, 0,
                                       probe.flags | CERT_STORE_READONLY_FLAG,
                                       const_cast<wchar_t*>(probe.name));
    if (store == nullptr) {
      std::fprintf(stderr, "tls: 打不开证书库 %ls（GetLastError %lu），跳过\n",
                   probe.name, ::GetLastError());
      continue;
    }
    const Status found = FindIssuerInStore(store, leaf, issuer);
    (void)::CertCloseStore(store, 0);
    if (IsOk(found)) {
      std::fprintf(stderr, "tls: 降级路径在本机证书库找到签发者（0x5F/0x75 不可用的替代来源）\n");
      return Status::Ok;
    }
  }
  std::fprintf(stderr, "tls: 1809 降级路径：本机 CA 库无签发者\n");
  return Status::ChainIncomplete;
}

// 读随包签发 CA：载有本代码的模块（exe/dll）旁边的 signaling-ca.pem（NYCD-428 现场证据：
// Schannel 手动校验模式下**不缓存**对端出示的中间证书，「本机库恰好有」在全新 1809 上
// 不成立，随包文件才是第一来源）。内容 PEM 或 DER；PEM 只取第一张（部署约定放签发 CA
// 一张）。不存在/读不到/解析失败一律返回 false，由调用方降级到本机库。
bool LoadBundledIssuerCa(std::vector<BYTE>* der) {
  HMODULE module = nullptr;
  if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&LoadBundledIssuerCa), &module)) {
    return false;
  }
  wchar_t module_path[MAX_PATH] = {0};
  const DWORD path_len = ::GetModuleFileNameW(module, module_path, MAX_PATH);
  if (path_len == 0 || path_len >= MAX_PATH) {
    return false;
  }
  std::wstring file_path(module_path);
  const std::wstring::size_type slash = file_path.find_last_of(L"\\/");
  file_path.erase(slash == std::wstring::npos ? 0 : slash + 1);
  file_path += L"signaling-ca.pem";

  HANDLE file = ::CreateFileW(file_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD size = ::GetFileSize(file, nullptr);
  bool loaded = false;
  if (size != INVALID_FILE_SIZE && size != 0) {
    std::vector<BYTE> raw(size);
    DWORD read = 0;
    if (::ReadFile(file, raw.data(), size, &read, nullptr) != FALSE && read == size) {
      if (raw[0] == '-') {
        // PEM：base64 证书格式（带头尾行）解回 DER。
        DWORD der_size = 0;
        if (::CryptStringToBinaryA(reinterpret_cast<const char*>(raw.data()),
                                   static_cast<DWORD>(raw.size()),
                                   CRYPT_STRING_BASE64HEADER, nullptr, &der_size, nullptr,
                                   nullptr) != FALSE) {
          der->assign(der_size, 0);
          if (::CryptStringToBinaryA(reinterpret_cast<const char*>(raw.data()),
                                     static_cast<DWORD>(raw.size()),
                                     CRYPT_STRING_BASE64HEADER, der->data(), &der_size,
                                     nullptr, nullptr) != FALSE) {
            der->resize(der_size);
            loaded = true;
          }
        }
      } else {
        *der = std::move(raw);  // 原样 DER
        loaded = true;
      }
    }
  }
  (void)::CloseHandle(file);
  return loaded;
}

// 降级路径入口（只在 0x5F/0x75 都拿不到数据时被调用），顺序按 NYCD-428 现场证据定：
//   1) 随包签发 CA（模块旁 signaling-ca.pem）—— 428 实测本机库不缓存出示的中间证书，
//      随包是可复现的第一来源；
//   2) 本机证书库（CurrentUser\CA → LocalMachine\CA → CurrentUser\ROOT）—— 兜底（手工
//      装过 CA 的机器照常工作）。
// 都没有 → ChainIncomplete。随包文件只是「提示」：能不能当签发者要过验签，是不是预期
// 身份仍由上层 pin 常量时间比较裁决 —— 文件被换最多导致 PinMismatch，不可能假接受。
Status FindIssuerFromFallbackSources(PCCERT_CONTEXT leaf, PCCERT_CONTEXT* issuer) {
  std::vector<BYTE> bundled;
  if (LoadBundledIssuerCa(&bundled)) {
    const Status from_bundle = FindIssuerInBytes(leaf, bundled.data(), bundled.size(), issuer);
    if (IsOk(from_bundle)) {
      std::fprintf(stderr, "tls: 降级命中随包签发 CA（signaling-ca.pem）\n");
      return Status::Ok;
    }
    std::fprintf(stderr, "tls: 随包 CA 未命中（%s），转本机 CA 库\n", StatusName(from_bundle));
  } else {
    std::fprintf(stderr, "tls: 无随包 CA（模块旁没有 signaling-ca.pem），转本机 CA 库\n");
  }
  const Status from_store = FindIssuerFromLocalStores(leaf, issuer);
  if (IsOk(from_store)) {
    std::fprintf(stderr, "tls: 降级在本机证书库命中签发者\n");
  }
  return from_store;
}

Status CreateTlsProvider(TlsProvider** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = new (std::nothrow) SchannelTlsProvider(false);
  return *out == nullptr ? Status::Internal : Status::Ok;
}

Status DialTls(const Endpoint& endpoint, std::string_view spki_pin_sha256_hex, std::uint32_t timeout_ms,
               Socket** out, std::string* negotiated_version, PeerPinSubject pin_subject,
               std::string* observed_peer_pin) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (endpoint.host[0] == '\0' || endpoint.port == 0) {
    return Status::InvalidArgument;
  }
  // 先在本地校验 pin 格式：格式错是调用方 bug，不该先建 TCP 再报错。
  // kNone（会话 SRP）与 kIssuerCAObserved（信令 TOFU）允许空 pin；正式钉身份的口径必须提供 pin。
  std::vector<std::uint8_t> expected_pin;
  const bool pin_required = PeerPinRequiresExpectedValue(pin_subject);
  if (pin_required != !spki_pin_sha256_hex.empty()) {
    std::fprintf(stderr, "tls: pin 口径与 pin 本身矛盾（钉身份时必须有 64 位 hex，不钉时必须为空）\n");
    return Status::InvalidArgument;
  }
  if (pin_required && !ParsePinHex(spki_pin_sha256_hex, &expected_pin)) {
    std::fprintf(stderr, "tls: --tls-pin 必须是 64 位 hex（SPKI SHA-256），收到 %zu 字符\n",
                 spki_pin_sha256_hex.size());
    return Status::InvalidArgument;
  }
  (void)expected_pin;  // 只做格式校验；实际比较在 provider 的握手内部完成
  const std::uint32_t total_ms = timeout_ms == 0 ? 5000u : timeout_ms;
  const Deadline deadline = Deadline::AfterMillis(total_ms);
  const std::uint32_t windows_build = tls_detail::CurrentWindowsBuildNumber();
  const bool os_legacy = tls_detail::ShouldUseLegacyTls12ForBuild(windows_build);
  // force_legacy 只用于 Win11 上 1.3 握手失败后的重试；Win10 的首次尝试由 provider
  // 按 OS build 自己选 legacy（这样日志能区分「Win10 直接走 1.2」与「1.3 失败后重试」）。
  bool force_legacy = false;
  Status last_status = Status::IoError;

  for (int attempt = 0; attempt < 2; ++attempt) {
    const std::uint32_t remaining_ms = deadline.RemainingMs();
    if (remaining_ms == 0) {
      return Status::Timeout;
    }
    Socket* raw_tcp = nullptr;
    const Status dial_status = Dial(endpoint, remaining_ms, &raw_tcp);
    if (!IsOk(dial_status) || raw_tcp == nullptr) {
      std::fprintf(stderr, "tls: 连接 %s:%u 失败\n", endpoint.host, static_cast<unsigned>(endpoint.port));
      return IsOk(dial_status) ? Status::IoError : dial_status;
    }
    std::unique_ptr<Socket> tcp(raw_tcp);

    TlsProvider* raw_provider = new (std::nothrow) SchannelTlsProvider(force_legacy);
    if (raw_provider == nullptr) {
      tcp->Close();
      return Status::Internal;
    }
    auto* concrete = static_cast<SchannelTlsProvider*>(raw_provider);
    std::unique_ptr<TlsProvider> provider(raw_provider);

    auto tls = std::make_unique<TlsSocket>(std::move(tcp), std::move(provider));
    const std::uint32_t handshake_ms = deadline.RemainingMs();
    if (handshake_ms == 0) {
      tls->Close();
      return Status::Timeout;
    }
    const Status handshake_status =
        tls->Handshake(endpoint.host, spki_pin_sha256_hex, handshake_ms, pin_subject);
    if (IsOk(handshake_status)) {
      (void)tls->SetTimeout(5000, 30000);
      if (negotiated_version != nullptr) {
        *negotiated_version = std::string(tls->negotiated_version());
      }
      // 成功路径也要交出「对端是谁」：tls.hpp 的契约写的是「成功与失败都写」，而改前只在
      // 失败时写。没有它，TOFU（首次连接记住服务器身份）就只能靠用户手抄指纹。
      if (observed_peer_pin != nullptr) {
        observed_peer_pin->assign(tls->peer_pin());
      }
      *out = tls.release();
      return Status::Ok;
    }
    // 先取指纹再 Close：Close 会清掉流状态，而「对方是谁」只存在于那条流里（NYCD-118）。
    if (observed_peer_pin != nullptr) {
      observed_peer_pin->assign(tls->peer_pin());
    }
    const bool modern_attempt = !concrete->UsedLegacy();
    tls->Close();
    last_status = handshake_status;
    // Win11 上 1.3 握手失败（对端只支持 1.2，如 Win10 宿主）时，换一条新 TCP 用
    // 1.2-legacy 重试。只重试一次；超时与身份类失败（PinMismatch/ChainIncomplete）
    // 不重试 —— 那些不是版本问题，重试只会把安全错误洗成超时（NYCD-34）。
    if (attempt == 0 && !os_legacy && modern_attempt && handshake_status == Status::IoError) {
      force_legacy = true;
      continue;
    }
    return handshake_status;
  }
  return last_status;
}

}  // namespace transport
}  // namespace nycdesk
