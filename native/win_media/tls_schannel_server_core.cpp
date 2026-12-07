// 会话通道服务端 TLS 机械层的实现（自签身份 / 服务端凭据 / AcceptSecurityContext 握手）。
//
// 版本纪律与客户端同口径：调用方给禁用位，产品侧禁用 1.2 以下；握手后由调用方复核 dwProtocol。
// 这里不做版本判断，也不碰「要不要双向认证」——那是策略，属于产品服务端。

#include "tls_schannel_server_core.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/transport/stored_identity_file.hpp"
#include "tls_schannel_stream.hpp"

namespace nycdesk {
namespace transport {
namespace tls_core {
namespace {

using tls_detail::HexFromBytes;
using tls_detail::SpkiSha256;

// ---- 最小 DER 编码（只覆盖 RSAPublicKey：SEQUENCE { INTEGER n, INTEGER e }）----
void AppendDerLength(std::vector<BYTE>* out, std::size_t length) {
  if (length < 0x80) {
    out->push_back(static_cast<BYTE>(length));
    return;
  }
  BYTE buffer[sizeof(std::size_t)] = {0};
  std::size_t count = 0;
  while (length != 0) {
    buffer[sizeof(std::size_t) - 1 - count] = static_cast<BYTE>(length & 0xFF);
    length >>= 8;
    ++count;
  }
  out->push_back(static_cast<BYTE>(0x80 | count));
  out->insert(out->end(), buffer + sizeof(std::size_t) - count, buffer + sizeof(std::size_t));
}

void AppendDerInteger(std::vector<BYTE>* out, const BYTE* data, std::size_t size) {
  while (size > 1 && data[0] == 0) {
    ++data;
    --size;
  }
  std::vector<BYTE> content;
  if ((data[0] & 0x80) != 0) {
    content.push_back(0);  // DER INTEGER 视为有符号，最高位为 1 时补 0。
  }
  content.insert(content.end(), data, data + size);
  out->push_back(0x02);
  AppendDerLength(out, content.size());
  out->insert(out->end(), content.begin(), content.end());
}

std::vector<BYTE> EncodeRsaPublicKeyDer(const std::vector<BYTE>& public_blob) {
  if (public_blob.size() < sizeof(BCRYPT_RSAKEY_BLOB)) {
    return {};
  }
  BCRYPT_RSAKEY_BLOB header{};
  std::memcpy(&header, public_blob.data(), sizeof(header));
  const std::size_t exponent_offset = sizeof(BCRYPT_RSAKEY_BLOB);
  const std::size_t modulus_offset = exponent_offset + header.cbPublicExp;
  if (public_blob.size() < modulus_offset + header.cbModulus) {
    return {};
  }
  std::vector<BYTE> body;
  AppendDerInteger(&body, public_blob.data() + modulus_offset, header.cbModulus);
  AppendDerInteger(&body, public_blob.data() + exponent_offset, header.cbPublicExp);
  std::vector<BYTE> der;
  der.push_back(0x30);
  AppendDerLength(&der, body.size());
  der.insert(der.end(), body.begin(), body.end());
  return der;
}

// 用证书里的公钥验一次 PKCS#1 v1.5 + SHA-256 签名。公钥与摘要本文件里都已经有，
// 这里只多花一次 BCrypt 导入 —— 换来的是"发出去的证书一定验得过"这条不变量。
bool SignatureVerifies(const std::vector<BYTE>& public_blob, const crypto::Sha256Digest& digest,
                       const BYTE* signature, std::size_t signature_size) {
  BCRYPT_ALG_HANDLE algorithm = 0;
  if (::BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_RSA_ALGORITHM, nullptr, 0) != ERROR_SUCCESS) {
    return false;
  }
  BCRYPT_KEY_HANDLE public_key = 0;
  const bool imported =
      ::BCryptImportKeyPair(algorithm, 0, BCRYPT_RSAPUBLIC_BLOB, &public_key,
                            const_cast<PUCHAR>(public_blob.data()), static_cast<ULONG>(public_blob.size()),
                            0) == ERROR_SUCCESS;
  bool verified = false;
  if (imported) {
    BCRYPT_PKCS1_PADDING_INFO padding{BCRYPT_SHA256_ALGORITHM};
    verified = ::BCryptVerifySignature(public_key, &padding, const_cast<PUCHAR>(digest.data()),
                                       static_cast<ULONG>(digest.size()),
                                       const_cast<PUCHAR>(signature),
                                       static_cast<ULONG>(signature_size), BCRYPT_PAD_PKCS1) == ERROR_SUCCESS;
    (void)::BCryptDestroyKey(public_key);
  }
  (void)::BCryptCloseAlgorithmProvider(algorithm, 0);
  return verified;
}

bool GenerateRsaKey(const std::wstring& container_name, NCRYPT_PROV_HANDLE* provider,
                    NCRYPT_KEY_HANDLE* key, bool restrict_export) {
  SECURITY_STATUS status = ::NCryptOpenStorageProvider(provider, MS_KEY_STORAGE_PROVIDER, 0);
  if (status != ERROR_SUCCESS) {
    std::fprintf(stderr, "tls: NCryptOpenStorageProvider 失败 0x%08lX\n", static_cast<unsigned long>(status));
    return false;
  }
  status = ::NCryptCreatePersistedKey(*provider, key, NCRYPT_RSA_ALGORITHM, container_name.c_str(), 0, 0);
  if (status != ERROR_SUCCESS) {
    std::fprintf(stderr, "tls: NCryptCreatePersistedKey 失败 0x%08lX\n", static_cast<unsigned long>(status));
    return false;
  }
  DWORD bits = 2048;
  (void)::NCryptSetProperty(*key, L"Length", reinterpret_cast<PBYTE>(&bits), sizeof(bits), 0);
  // 导出策略必须显式写：CNG 持久容器的默认值在不同 Windows 版本上不一致，而"能不能导出"
  // 决定导出的 PKCS#12 里有没有私钥（没有的话下一次启动导入时才暴露）。
  DWORD policy = restrict_export ? 0 : 1;
  (void)::NCryptSetProperty(*key, NCRYPT_EXPORT_POLICY_PROPERTY, reinterpret_cast<PBYTE>(&policy),
                            sizeof(policy), 0);
  status = ::NCryptFinalizeKey(*key, 0);
  if (status != ERROR_SUCCESS) {
    std::fprintf(stderr, "tls: NCryptFinalizeKey 失败 0x%08lX\n", static_cast<unsigned long>(status));
    (void)::NCryptDeleteKey(*key, 0);
    *key = 0;
    return false;
  }
  return true;
}

}  // namespace

bool EphemeralIdentity::Create(const wchar_t* subject_cn, const std::wstring& container_name,
                               DWORD validity_days) {
  if (!GenerateRsaKey(container_name, &provider_, &key_, false)) {
    return false;
  }
  DWORD public_size = 0;
  if (::NCryptExportKey(key_, 0, BCRYPT_RSAPUBLIC_BLOB, nullptr, nullptr, 0, &public_size, 0) !=
      ERROR_SUCCESS) {
    std::fprintf(stderr, "tls: 导出公钥(size) 失败 0x%08lX\n", static_cast<unsigned long>(::GetLastError()));
    return false;
  }
  std::vector<BYTE> public_blob(public_size);
  if (::NCryptExportKey(key_, 0, BCRYPT_RSAPUBLIC_BLOB, nullptr, public_blob.data(), public_size,
                        &public_size, 0) != ERROR_SUCCESS) {
    std::fprintf(stderr, "tls: 导出公钥失败 0x%08lX\n", static_cast<unsigned long>(::GetLastError()));
    return false;
  }
  const std::vector<BYTE> rsa_public_der = EncodeRsaPublicKeyDer(public_blob);
  if (rsa_public_der.empty()) {
    std::fprintf(stderr, "tls: RSAPublicKey DER 编码失败\n");
    return false;
  }

  DWORD name_size = 0;
  (void)::CertStrToNameW(X509_ASN_ENCODING, subject_cn, CERT_X500_NAME_STR, nullptr, nullptr,
                         &name_size, nullptr);
  std::vector<BYTE> name_der(name_size);
  if (!::CertStrToNameW(X509_ASN_ENCODING, subject_cn, CERT_X500_NAME_STR, nullptr,
                        name_der.data(), &name_size, nullptr)) {
    std::fprintf(stderr, "tls: CertStrToNameW 失败 %lu\n", ::GetLastError());
    return false;
  }

  // serverAuth EKU：Schannel 的服务端凭据要求证书能当服务端证书用。
  CERT_ENHKEY_USAGE eku{};
  LPSTR server_auth = const_cast<LPSTR>(szOID_PKIX_KP_SERVER_AUTH);
  eku.cUsageIdentifier = 1;
  eku.rgpszUsageIdentifier = &server_auth;
  BYTE eku_encoded[128] = {0};
  DWORD eku_size = sizeof(eku_encoded);
  if (!::CryptEncodeObjectEx(X509_ASN_ENCODING, szOID_ENHANCED_KEY_USAGE, &eku, 0, nullptr, eku_encoded,
                             &eku_size)) {
    std::fprintf(stderr, "tls: EKU 编码失败 %lu\n", ::GetLastError());
    return false;
  }

  FILETIME not_before{};
  ::GetSystemTimeAsFileTime(&not_before);
  ULARGE_INTEGER not_after_value{};
  not_after_value.LowPart = not_before.dwLowDateTime;
  not_after_value.HighPart = not_before.dwHighDateTime;
  not_after_value.QuadPart += static_cast<unsigned long long>(validity_days) * 24ull * 60ull * 60ull *
                              10000000ull;
  FILETIME not_after{};
  not_after.dwLowDateTime = not_after_value.LowPart;
  not_after.dwHighDateTime = not_after_value.HighPart;

  BYTE serial[4] = {1, 0, 0, 0};
  CERT_EXTENSION extension{};
  extension.pszObjId = const_cast<LPSTR>(szOID_ENHANCED_KEY_USAGE);
  extension.fCritical = FALSE;
  extension.Value.cbData = eku_size;
  extension.Value.pbData = eku_encoded;

  BYTE null_parameters[2] = {0x05, 0x00};  // RSA 算法参数：ASN.1 NULL
  CERT_PUBLIC_KEY_INFO public_key_info{};
  public_key_info.Algorithm.pszObjId = const_cast<LPSTR>(szOID_RSA_RSA);
  public_key_info.Algorithm.Parameters.cbData = sizeof(null_parameters);
  public_key_info.Algorithm.Parameters.pbData = null_parameters;
  public_key_info.PublicKey.cUnusedBits = 0;
  public_key_info.PublicKey.cbData = static_cast<DWORD>(rsa_public_der.size());
  public_key_info.PublicKey.pbData = const_cast<BYTE*>(rsa_public_der.data());

  CERT_INFO info{};
  info.dwVersion = CERT_V3;
  info.SerialNumber.cbData = sizeof(serial);
  info.SerialNumber.pbData = serial;
  info.SignatureAlgorithm.pszObjId = const_cast<LPSTR>(szOID_RSA_SHA256RSA);
  info.Issuer.cbData = name_size;
  info.Issuer.pbData = name_der.data();
  info.NotBefore = not_before;
  info.NotAfter = not_after;
  info.Subject.cbData = name_size;
  info.Subject.pbData = name_der.data();
  info.SubjectPublicKeyInfo = public_key_info;
  info.cExtension = 1;
  info.rgExtension = &extension;

  DWORD tbs_size = 0;
  if (!::CryptEncodeObjectEx(X509_ASN_ENCODING, X509_CERT_TO_BE_SIGNED, &info, 0, nullptr, nullptr, &tbs_size)) {
    std::fprintf(stderr, "tls: TBS 编码(size) 失败 %lu\n", ::GetLastError());
    return false;
  }
  std::vector<BYTE> tbs(tbs_size);
  if (!::CryptEncodeObjectEx(X509_ASN_ENCODING, X509_CERT_TO_BE_SIGNED, &info, 0, nullptr, tbs.data(), &tbs_size)) {
    std::fprintf(stderr, "tls: TBS 编码失败 %lu\n", ::GetLastError());
    return false;
  }
  tbs.resize(tbs_size);

  const crypto::Sha256Digest digest = crypto::Sha256(MakeSpan(tbs.data(), tbs.size()));
  BCRYPT_PKCS1_PADDING_INFO padding_info{BCRYPT_SHA256_ALGORITHM};
  DWORD signature_size = 0;
  if (::NCryptSignHash(key_, &padding_info, const_cast<BYTE*>(digest.data()),
                       static_cast<DWORD>(digest.size()), nullptr, 0, &signature_size,
                       BCRYPT_PAD_PKCS1) != ERROR_SUCCESS) {
    std::fprintf(stderr, "tls: 签名(size) 失败 0x%08lX\n", static_cast<unsigned long>(::GetLastError()));
    return false;
  }
  std::vector<BYTE> signature(signature_size);
  if (::NCryptSignHash(key_, &padding_info, const_cast<BYTE*>(digest.data()),
                       static_cast<DWORD>(digest.size()), signature.data(), signature_size, &signature_size,
                       BCRYPT_PAD_PKCS1) != ERROR_SUCCESS) {
    std::fprintf(stderr, "tls: 签名失败 0x%08lX\n", static_cast<unsigned long>(::GetLastError()));
    return false;
  }
  signature.resize(signature_size);

  CERT_SIGNED_CONTENT_INFO signed_info{};
  signed_info.ToBeSigned.cbData = static_cast<DWORD>(tbs.size());
  signed_info.ToBeSigned.pbData = tbs.data();
  signed_info.SignatureAlgorithm.pszObjId = const_cast<LPSTR>(szOID_RSA_SHA256RSA);
  signed_info.Signature.cbData = static_cast<DWORD>(signature.size());
  signed_info.Signature.cUnusedBits = 0;

  // 签名的**字节序**在这里两头都不许假设：NCryptSignHash 给的是 CNG 口径的大端，而
  // CryptEncodeObjectEx(X509_CERT) 按 CryptoAPI 的老约定（签名在内存里还是 CryptSignHash
  // 那个年代的小端）把它**反转后**写进 DER —— 本机实测：递进去的首字节，在 DER 里成了末字节。
  // 以前就是原样递过去，于是发出去的是一张"自签却自签验不过"的证书：Schannel 客户端和带
  // pin 的 Android 都不看自签名，只有 Android「空 pin + 配对码」那条路要靠它判定自签
  // （TlsPin.identityOf），失败表现是 TLS_CHAIN_INCOMPLETE —— 缺陷正是这样躲过了所有既有用例。
  //
  // 判据只认一条：**DER 末尾那段 signatureValue 能用证书里的公钥验过**。两种递法各编一次，
  // 谁验过用谁；都验不过就让身份创建失败，绝不发一张客户端验不过的证书出去。
  std::vector<BYTE> certificate_der;
  for (const bool reverse_for_encoder : {true, false}) {
    std::vector<BYTE> encoder_signature(signature);
    if (reverse_for_encoder) {
      std::reverse(encoder_signature.begin(), encoder_signature.end());
    }
    signed_info.Signature.pbData = encoder_signature.data();

    DWORD der_size = 0;
    if (!::CryptEncodeObjectEx(X509_ASN_ENCODING, X509_CERT, &signed_info, 0, nullptr, nullptr, &der_size)) {
      std::fprintf(stderr, "tls: 证书编码(size) 失败 %lu\n", ::GetLastError());
      return false;
    }
    certificate_der.assign(der_size, 0);
    if (!::CryptEncodeObjectEx(X509_ASN_ENCODING, X509_CERT, &signed_info, 0, nullptr,
                               certificate_der.data(), &der_size)) {
      std::fprintf(stderr, "tls: 证书编码失败 %lu\n", ::GetLastError());
      return false;
    }
    certificate_der.resize(der_size);
    // signatureValue 是证书的最后一个元素（BIT STRING），它后面不再有任何字节，
    // 所以 DER 的末尾就是它本身，原地验，不另做 ASN.1 解析。
    if (certificate_der.size() > signature.size() &&
        SignatureVerifies(public_blob, digest, certificate_der.data() + certificate_der.size() -
                                                             signature.size(),
                          signature.size())) {
      break;
    }
    certificate_der.clear();
  }
  if (certificate_der.empty()) {
    std::fprintf(stderr, "tls: 编出来的证书 signatureValue 验不过（两种字节序都试过）\n");
    return false;
  }

  cert_ = ::CertCreateCertificateContext(X509_ASN_ENCODING, certificate_der.data(),
                                             static_cast<DWORD>(certificate_der.size()));
  if (cert_ == nullptr) {
    std::fprintf(stderr, "tls: CertCreateCertificateContext 失败 %lu\n", ::GetLastError());
    return false;
  }
  // 用 KEY_PROV_INFO 把证书绑到命名持久容器（Schannel 服务端凭据只认这种绑定）。
  // provider / key 句柄必须活到证书销毁之后（见 identity 的析构顺序）。
  {
    static std::wstring provider_name = MS_KEY_STORAGE_PROVIDER;
    CRYPT_KEY_PROV_INFO prov_info{};
    prov_info.pwszContainerName = const_cast<LPWSTR>(container_name.c_str());
    prov_info.pwszProvName = const_cast<LPWSTR>(provider_name.c_str());
    prov_info.dwProvType = 0;
    prov_info.dwKeySpec = AT_KEYEXCHANGE;
    prov_info.dwFlags = 0;
    if (!::CertSetCertificateContextProperty(cert_, CERT_KEY_PROV_INFO_PROP_ID, 0, &prov_info)) {
      std::fprintf(stderr, "tls: 绑定容器失败 %lu\n", ::GetLastError());
      return false;
    }
  }
  return true;
}

EphemeralIdentity::~EphemeralIdentity() {
  if (cert_ != nullptr) {
    (void)::CertFreeCertificateContext(cert_);
    cert_ = nullptr;
  }
  if (key_ != 0) {
    // NCryptDeleteKey(…, 0) 同时删掉持久容器并释放句柄：开发/测试路径不留密钥痕迹。
    (void)::NCryptDeleteKey(key_, 0);
    key_ = 0;
  }
  if (provider_ != 0) {
    (void)::NCryptFreeObject(provider_);
    provider_ = 0;
  }
}

bool ExportIdentityPfx(PCCERT_CONTEXT cert, const std::string& path) {
  HCERTSTORE store =
      cert == nullptr ? nullptr : ::CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
  CRYPT_DATA_BLOB probe{};
  const bool ready =
      store != nullptr && !path.empty() &&
      ::CertAddCertificateContextToStore(store, cert, CERT_STORE_ADD_ALWAYS, nullptr) != FALSE &&
      ::PFXExportCertStore(store, &probe, nullptr, EXPORT_PRIVATE_KEYS) != FALSE;
  std::string bytes(ready ? probe.cbData : 0, '\0');
  CRYPT_DATA_BLOB pfx{probe.cbData, ready ? reinterpret_cast<BYTE*>(bytes.data()) : nullptr};
  const bool exported =
      ready && ::PFXExportCertStore(store, &pfx, nullptr, EXPORT_PRIVATE_KEYS) != FALSE;
  if (store != nullptr) { (void)::CertCloseStore(store, 0); }
  if (!exported) {
    std::fprintf(stderr, "tls: PFX 导出失败 %lu（私钥不可导出或证书没绑定容器）\n", ::GetLastError());
    return false;
  }
  bytes.resize(pfx.cbData);
  return IsOk(WriteStoredIdentityFile(path, bytes));
}

bool SpkiPinHex(PCCERT_CONTEXT cert, std::string* hex) {
  if (cert == nullptr || hex == nullptr) {
    return false;
  }
  std::vector<std::uint8_t> digest;
  if (!SpkiSha256(cert, &digest)) {
    std::fprintf(stderr, "tls: 无法计算证书 SPKI\n");
    return false;
  }
  *hex = HexFromBytes(digest);
  return hex->size() == 64;
}

SECURITY_STATUS AcquireServerCredential(PCCERT_CONTEXT cert, DWORD disabled_protocols, CredHandle* cred) {
  // TLS 1.3 的 Schannel 凭据必须用 SCH_CREDENTIALS(v5) + TLS_PARAMETERS；旧的 SCHANNEL_CRED
  // 即使填了 SP_PROT_TLS1_3_SERVER 也会被拒为 SEC_E_NO_CREDENTIALS(0x8009030E)（实测）。
  // SCH_CRED_DISABLE_RECONNECTS：握手不标记为可恢复，服务端因此不发 TLS 1.3
  // NewSessionTicket —— Schannel 客户端把它当 renegotiation，DecryptMessage 报
  // SEC_E_CONTEXT_EXPIRED，与应用数据读取无关却会打断连接（实测 0x80090317）。
  SCH_CREDENTIALS modern{};
  TLS_PARAMETERS tls_parameters{};
  modern.dwVersion = SCH_CREDENTIALS_VERSION;
  modern.dwFlags = SCH_CRED_NO_SYSTEM_MAPPER | SCH_CRED_DISABLE_RECONNECTS;
  modern.cCreds = 1;
  modern.paCred = &cert;
  tls_parameters.grbitDisabledProtocols = disabled_protocols;
  modern.cTlsParameters = 1;
  modern.pTlsParameters = &tls_parameters;
  TimeStamp expiry{};
  return ::AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_INBOUND, nullptr,
                                     &modern, nullptr, nullptr, cred, &expiry);
}

HandshakeResult RunServerHandshake(CredHandle* cred, CtxtHandle* ctx, bool* started, DWORD request_flags,
                                   const HandshakeIo& io) {
  if (cred == nullptr || ctx == nullptr || started == nullptr || !io.read_record || !io.write_record) {
    return HandshakeResult::IoError;
  }
  std::vector<char> record;
  bool first = true;
  for (int iteration = 0; iteration < 64; ++iteration) {
    // 服务端必须先拿到 ClientHello 才有上下文可建；Schannel 在无输入时返回
    // SEC_E_INCOMPLETE_MESSAGE 且*不*创建句柄，此时仍算 first。
    if (record.empty()) {
      const IoResult read = io.read_record(&record);
      if (read == IoResult::Timeout) {
        std::fprintf(stderr, "tls: 服务端握手读记录超时\n");
        return HandshakeResult::Timeout;
      }
      if (read != IoResult::Ok) {
        std::fprintf(stderr, "tls: 服务端握手读记录失败（对端不是 TLS，或已关闭）\n");
        return HandshakeResult::IoError;
      }
    }
    SecBuffer in_buffer{};
    in_buffer.BufferType = SECBUFFER_TOKEN;
    in_buffer.cbBuffer = static_cast<unsigned long>(record.size());
    in_buffer.pvBuffer = record.empty() ? nullptr : record.data();
    SecBufferDesc in_desc{SECBUFFER_VERSION, 1, &in_buffer};

    SecBuffer out_buffer{};
    out_buffer.BufferType = SECBUFFER_TOKEN;
    SecBufferDesc out_desc{SECBUFFER_VERSION, 1, &out_buffer};

    DWORD out_flags = 0;
    TimeStamp expiry{};
    const SECURITY_STATUS status = ::AcceptSecurityContext(
        cred, first ? nullptr : ctx, &in_desc, request_flags, SECURITY_NATIVE_DREP, first ? ctx : nullptr,
        &out_desc, &out_flags, &expiry);
    if (status == SEC_E_OK || status == SEC_I_CONTINUE_NEEDED) {
      first = false;
      *started = true;
    }
    if (out_buffer.pvBuffer != nullptr) {
      const bool sent = io.write_record(static_cast<const char*>(out_buffer.pvBuffer), out_buffer.cbBuffer);
      ::FreeContextBuffer(out_buffer.pvBuffer);
      if (!sent) {
        std::fprintf(stderr, "tls: 服务端握手写记录失败\n");
        return HandshakeResult::IoError;
      }
    }
    if (status == SEC_E_OK) {
      return *started ? HandshakeResult::Ok : HandshakeResult::IoError;
    }
    if (status == SEC_I_CONTINUE_NEEDED) {
      record.clear();
      continue;
    }
    if (status == SEC_E_INCOMPLETE_MESSAGE) {
      std::vector<char> more;
      const IoResult read = io.read_record(&more);
      if (read == IoResult::Timeout) {
        return HandshakeResult::Timeout;
      }
      if (read != IoResult::Ok) {
        return HandshakeResult::IoError;
      }
      record.insert(record.end(), more.begin(), more.end());
      continue;
    }
    std::fprintf(stderr, "tls: AcceptSecurityContext 失败 0x%08lX\n", static_cast<unsigned long>(status));
    return HandshakeResult::IoError;
  }
  return HandshakeResult::IoError;  // 64 轮还没谈完 = 对端在灌垃圾
}

}  // namespace tls_core
}  // namespace transport
}  // namespace nycdesk
