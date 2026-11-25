// W1.6b：TLS 记录层回环测试（R-10 pin / R-11 七类用例）。
//
// 为什么必须是**真回环**而不是 FakeSocket：
//   R-11 要证明的是"Schannel 解出来的记录在任意 TCP 切分下都不丢、不串、不越过 deadline"。
//   FakeSocket 只能证明我们自己的缓冲区逻辑，证明不了 DecryptMessage 的 EXTRA/分片行为；
//   真实 TLS 记录必须由真实服务端产生。
//
// 组成：
//   1. 自签服务端证书：CNG 生成 2048 RSA（进程唯一命名容器，析构即删），
//      证书结构用 CryptoAPI 模板编码，签名走 NCryptSignHash —— 不把任何私钥写进仓库。
//   2. Schannel 服务端：只监听 127.0.0.1 的临时端口，握手完成后按脚本发明文并关闭。
//      服务端凭据带 SCH_CRED_DISABLE_RECONNECTS：Schannel 客户端处理不了 TLS 1.3 的
//      post-handshake NewSessionTicket，与信令服务 SessionTicketsDisabled 同口径。
//   3. 分片客户端：`FragmentingSocket` 把底层 TCP 的每次 Recv 限制为 N 字节，
//      从而**确定性**制造"记录头逐字节到达""记录体分片""多记录一次到达"。
//
// 用例（对应 v2 计划 §4.4 第 1–7 项 + R-10）：
//   1. 逐字节读记录头（chunk=1）
//   2. 记录体分片（chunk=3）
//   3. 多 record 粘连：两条记录在同一 TCP 段内到达
//   4. 粘连后第二条记录完整（等价于 SECBUFFER_EXTRA 不明文丢失）
//   5. 接收缓冲小于明文长度（7 字节 cap 读完 4KB）
//   5b. 零长应用数据记录不报错、不吞后续记录
//   5c. 最大记录（16 KiB 明文）配 100 字节 cap 仍按序完整
//   6. 慢发送不重置总 deadline（握手超时必须在预算内返回）
//   7. EOF 与 timeout 可区分
//   8. R-10：pin 不符在握手内部失败，且失败后无可用流
//   9. 协商版本与服务端一致（"握手期 → 应用期"切换由每条用例的首条记录覆盖）
// 第 9 项中的 TLS 1.2-legacy 路径按计划在 1809 实机覆盖（`reports/evidence/p1-e7/...`），
// 本机只断言"协商版本与服务端一致"，不伪造 1.2。

#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS

#include <winsock2.h>
#include <ws2tcpip.h>

#include <windows.h>
#include <winternl.h>

#include <wincrypt.h>
#include <schannel.h>
#include <security.h>
#include <sspi.h>
#include <bcrypt.h>
#include <ncrypt.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace {

using nycdesk::Status;
using nycdesk::transport::Endpoint;
using nycdesk::transport::Socket;
using nycdesk::transport::TlsProvider;
using nycdesk::transport::TlsSocket;

int g_failures = 0;

void Check(bool ok, const char* what, int line) {
  if (!ok) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
    ++g_failures;
  }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)

std::uint32_t ElapsedMs(std::chrono::steady_clock::time_point start) {
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count();
  return static_cast<std::uint32_t>(elapsed);
}

// ---------------------------------------------------------------------------
// 1) 自签服务端证书
// ---------------------------------------------------------------------------

struct TestCertificate {
  PCCERT_CONTEXT cert{nullptr};
  NCRYPT_KEY_HANDLE key{0};
  NCRYPT_PROV_HANDLE provider{0};

  ~TestCertificate() {
    if (cert != nullptr) {
      ::CertFreeCertificateContext(cert);
      cert = nullptr;
    }
    if (key != 0) {
      // NCryptDeleteKey(…, 0) 同时删除持久容器与释放句柄，测试不留任何密钥痕迹。
      (void)::NCryptDeleteKey(key, 0);
      key = 0;
    }
    if (provider != 0) {
      ::NCryptFreeObject(provider);
      provider = 0;
    }
  }
};

// --- 最小 DER 编码（只覆盖 RSAPublicKey：SEQUENCE { INTEGER n, INTEGER e }）---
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

// 密钥为什么必须是**持久命名容器**：
//   Schannel 服务端凭据只认 CERT_KEY_PROV_INFO 指向的容器；临时 CNG 句柄（CERT_KEY_CONTEXT）
//   与 PKCS12_NO_PERSIST_KEY 都被拒绝为 SEC_E_NO_CREDENTIALS（实测）。
//   容器按进程号唯一命名，TestCertificate 析构时删除。
bool GenerateRsaKey(const std::wstring& container_name, NCRYPT_PROV_HANDLE* provider,
                    NCRYPT_KEY_HANDLE* key) {
  SECURITY_STATUS status = ::NCryptOpenStorageProvider(provider, MS_KEY_STORAGE_PROVIDER, 0);
  if (status != ERROR_SUCCESS) {
    std::fprintf(stderr, "cert: NCryptOpenStorageProvider 失败 0x%08lX\n",
                 static_cast<unsigned long>(status));
    return false;
  }
  status =
      ::NCryptCreatePersistedKey(*provider, key, NCRYPT_RSA_ALGORITHM, container_name.c_str(), 0, 0);
  if (status != ERROR_SUCCESS) {
    std::fprintf(stderr, "cert: NCryptCreatePersistedKey 失败 0x%08lX\n",
                 static_cast<unsigned long>(status));
    return false;
  }
  DWORD bits = 2048;
  (void)::NCryptSetProperty(*key, L"Length", reinterpret_cast<PBYTE>(&bits), sizeof(bits), 0);
  status = ::NCryptFinalizeKey(*key, 0);
  if (status != ERROR_SUCCESS) {
    std::fprintf(stderr, "cert: NCryptFinalizeKey 失败 0x%08lX\n",
                 static_cast<unsigned long>(status));
    (void)::NCryptDeleteKey(*key, 0);
    *key = 0;
    return false;
  }
  return true;
}

bool CreateSelfSignedCertificate(TestCertificate* out, const std::wstring& container_name) {
  if (out == nullptr) {
    return false;
  }
  // 证书结构用 CryptoAPI 模板编码（X509_CERT_TO_BE_SIGNED / X509_CERT），只把"密钥 + 签名"
  // 换成 CNG：CryptoAPI 的证书封装会向 CSP 查持久容器，在受限进程里直接 AccessDenied。
  if (!GenerateRsaKey(container_name, &out->provider, &out->key)) {
    std::fprintf(stderr, "cert: 生成 CNG 密钥失败 0x%08lX\n",
                 static_cast<unsigned long>(::GetLastError()));
    return false;
  }
  DWORD public_size = 0;
  if (::NCryptExportKey(out->key, 0, BCRYPT_RSAPUBLIC_BLOB, nullptr, nullptr, 0, &public_size, 0) !=
      ERROR_SUCCESS) {
    std::fprintf(stderr, "cert: 导出公钥(size) 失败 0x%08lX\n",
                 static_cast<unsigned long>(::GetLastError()));
    return false;
  }
  std::vector<BYTE> public_blob(public_size);
  if (::NCryptExportKey(out->key, 0, BCRYPT_RSAPUBLIC_BLOB, nullptr, public_blob.data(), public_size,
                        &public_size, 0) != ERROR_SUCCESS) {
    std::fprintf(stderr, "cert: 导出公钥失败 0x%08lX\n",
                 static_cast<unsigned long>(::GetLastError()));
    return false;
  }
  const std::vector<BYTE> rsa_public_der = EncodeRsaPublicKeyDer(public_blob);
  if (rsa_public_der.empty()) {
    std::fprintf(stderr, "cert: RSAPublicKey DER 编码失败\n");
    return false;
  }

  DWORD name_size = 0;
  (void)::CertStrToNameW(X509_ASN_ENCODING, L"CN=NYCDesk W1.6b Loopback", CERT_X500_NAME_STR, nullptr,
                         nullptr, &name_size, nullptr);
  std::vector<BYTE> name_der(name_size);
  if (!::CertStrToNameW(X509_ASN_ENCODING, L"CN=NYCDesk W1.6b Loopback", CERT_X500_NAME_STR, nullptr,
                        name_der.data(), &name_size, nullptr)) {
    std::fprintf(stderr, "cert: CertStrToNameW 失败 %lu\n", ::GetLastError());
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
    std::fprintf(stderr, "cert: EKU 编码失败 %lu\n", ::GetLastError());
    return false;
  }

  FILETIME not_before{};
  ::GetSystemTimeAsFileTime(&not_before);
  ULARGE_INTEGER not_after_value{};
  not_after_value.LowPart = not_before.dwLowDateTime;
  not_after_value.HighPart = not_before.dwHighDateTime;
  not_after_value.QuadPart += 24ull * 60ull * 60ull * 10000000ull;  // +1 天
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
  if (!::CryptEncodeObjectEx(X509_ASN_ENCODING, X509_CERT_TO_BE_SIGNED, &info, 0, nullptr, nullptr,
                             &tbs_size)) {
    std::fprintf(stderr, "cert: TBS 编码(size) 失败 %lu\n", ::GetLastError());
    return false;
  }
  std::vector<BYTE> tbs(tbs_size);
  if (!::CryptEncodeObjectEx(X509_ASN_ENCODING, X509_CERT_TO_BE_SIGNED, &info, 0, nullptr, tbs.data(),
                             &tbs_size)) {
    std::fprintf(stderr, "cert: TBS 编码失败 %lu\n", ::GetLastError());
    return false;
  }
  tbs.resize(tbs_size);

  // 对 TBS 做 SHA-256 + PKCS#1 v1.5 签名（CNG 直接输出大端，不需要像 CSP 那样反转）。
  const nycdesk::crypto::Sha256Digest digest =
      nycdesk::crypto::Sha256(nycdesk::MakeSpan(tbs.data(), tbs.size()));
  BCRYPT_PKCS1_PADDING_INFO padding_info{BCRYPT_SHA256_ALGORITHM};
  DWORD signature_size = 0;
  if (::NCryptSignHash(out->key, &padding_info, const_cast<BYTE*>(digest.data()),
                       static_cast<DWORD>(digest.size()), nullptr, 0, &signature_size,
                       BCRYPT_PAD_PKCS1) != ERROR_SUCCESS) {
    std::fprintf(stderr, "cert: 签名(size) 失败 0x%08lX\n",
                 static_cast<unsigned long>(::GetLastError()));
    return false;
  }
  std::vector<BYTE> signature(signature_size);
  if (::NCryptSignHash(out->key, &padding_info, const_cast<BYTE*>(digest.data()),
                       static_cast<DWORD>(digest.size()), signature.data(), signature_size,
                       &signature_size, BCRYPT_PAD_PKCS1) != ERROR_SUCCESS) {
    std::fprintf(stderr, "cert: 签名失败 0x%08lX\n", static_cast<unsigned long>(::GetLastError()));
    return false;
  }
  signature.resize(signature_size);

  CERT_SIGNED_CONTENT_INFO signed_info{};
  signed_info.ToBeSigned.cbData = static_cast<DWORD>(tbs.size());
  signed_info.ToBeSigned.pbData = tbs.data();
  signed_info.SignatureAlgorithm.pszObjId = const_cast<LPSTR>(szOID_RSA_SHA256RSA);
  signed_info.Signature.cbData = static_cast<DWORD>(signature.size());
  signed_info.Signature.pbData = signature.data();
  signed_info.Signature.cUnusedBits = 0;

  DWORD der_size = 0;
  if (!::CryptEncodeObjectEx(X509_ASN_ENCODING, X509_CERT, &signed_info, 0, nullptr, nullptr, &der_size)) {
    std::fprintf(stderr, "cert: 证书编码(size) 失败 %lu\n", ::GetLastError());
    return false;
  }
  std::vector<BYTE> certificate_der(der_size);
  if (!::CryptEncodeObjectEx(X509_ASN_ENCODING, X509_CERT, &signed_info, 0, nullptr, certificate_der.data(),
                             &der_size)) {
    std::fprintf(stderr, "cert: 证书编码失败 %lu\n", ::GetLastError());
    return false;
  }
  certificate_der.resize(der_size);

  out->cert = ::CertCreateCertificateContext(X509_ASN_ENCODING, certificate_der.data(),
                                             static_cast<DWORD>(certificate_der.size()));
  if (out->cert == nullptr) {
    std::fprintf(stderr, "cert: CertCreateCertificateContext 失败 %lu\n", ::GetLastError());
    return false;
  }
  // 用 KEY_PROV_INFO 把证书绑到命名持久容器（Schannel 服务端凭据只认这种绑定）；
  // provider / key 句柄必须活到证书销毁之后（见析构顺序）。
  {
    static std::wstring provider_name = MS_KEY_STORAGE_PROVIDER;
    CRYPT_KEY_PROV_INFO prov_info{};
    prov_info.pwszContainerName = const_cast<LPWSTR>(container_name.c_str());
    prov_info.pwszProvName = const_cast<LPWSTR>(provider_name.c_str());
    prov_info.dwProvType = 0;
    prov_info.dwKeySpec = AT_KEYEXCHANGE;
    prov_info.dwFlags = 0;
    if (!::CertSetCertificateContextProperty(out->cert, CERT_KEY_PROV_INFO_PROP_ID, 0, &prov_info)) {
      std::fprintf(stderr, "cert: 绑定容器失败 %lu\n", ::GetLastError());
      return false;
    }
  }
  return true;
}

std::string SpkiPinHex(PCCERT_CONTEXT cert) {
  DWORD size = 0;
  if (!::CryptEncodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, X509_PUBLIC_KEY_INFO,
                             &cert->pCertInfo->SubjectPublicKeyInfo, 0, nullptr, nullptr, &size)) {
    return std::string();
  }
  std::vector<BYTE> der(size);
  if (!::CryptEncodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, X509_PUBLIC_KEY_INFO,
                             &cert->pCertInfo->SubjectPublicKeyInfo, 0, nullptr, der.data(), &size)) {
    return std::string();
  }
  const nycdesk::crypto::Sha256Digest digest =
      nycdesk::crypto::Sha256(nycdesk::MakeSpan(der.data(), der.size()));
  static const char kHex[] = "0123456789abcdef";
  std::string text;
  text.reserve(digest.size() * 2);
  for (const std::uint8_t value : digest) {
    text.push_back(kHex[value >> 4]);
    text.push_back(kHex[value & 0x0F]);
  }
  return text;
}

// ---------------------------------------------------------------------------
// 2) Schannel 服务端（只用于测试）
// ---------------------------------------------------------------------------

SECURITY_STATUS AcquireServerCredential(PCCERT_CONTEXT cert, CredHandle* cred) {
  // TLS 1.3 的 Schannel 凭据必须用 SCH_CREDENTIALS(v5) + TLS_PARAMETERS；旧的 SCHANNEL_CRED
  // 即使填了 SP_PROT_TLS1_3_SERVER 也会以 SEC_E_NO_CREDENTIALS(0x8009030E) 拒绝（实测）。
  // SCH_CRED_DISABLE_RECONNECTS：握手不标记为可恢复，服务端因此不发 TLS 1.3
  // NewSessionTicket —— Schannel 客户端把它当 renegotiation，DecryptMessage 报
  // SEC_E_CONTEXT_EXPIRED，与应用数据读取无关却会打断连接（实测 0x80090317）。
  SCH_CREDENTIALS modern{};
  TLS_PARAMETERS tls_parameters{};
  modern.dwVersion = SCH_CREDENTIALS_VERSION;
  modern.dwFlags = SCH_CRED_NO_SYSTEM_MAPPER | SCH_CRED_DISABLE_RECONNECTS;
  modern.cCreds = 1;
  modern.paCred = &cert;
  // 只禁用 SSL3/1.0/1.1，保留 1.3 与 1.2（旧系统走 1.2-legacy，D-026）。
  tls_parameters.grbitDisabledProtocols =
      SP_PROT_SSL3_SERVER | SP_PROT_TLS1_SERVER | SP_PROT_TLS1_1_SERVER;
  modern.cTlsParameters = 1;
  modern.pTlsParameters = &tls_parameters;
  TimeStamp expiry{};
  return ::AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_INBOUND,
                                     nullptr, &modern, nullptr, nullptr, cred, &expiry);
}

bool ReadExactSocket(SOCKET socket_handle, char* dest, int need) {
  int got = 0;
  while (got < need) {
    const int n = ::recv(socket_handle, dest + got, need - got, 0);
    if (n <= 0) {
      return false;
    }
    got += n;
  }
  return true;
}

// 服务端也按 TLS 记录精确读：握手 token 与紧邻的 Finished/应用数据不能混在一个缓冲区里。
bool ReadRecordSocket(SOCKET socket_handle, std::vector<char>* record) {
  char header[5] = {0};
  if (!ReadExactSocket(socket_handle, header, 5)) {
    return false;
  }
  const std::size_t payload =
      (static_cast<std::size_t>(static_cast<unsigned char>(header[3])) << 8) |
      static_cast<std::size_t>(static_cast<unsigned char>(header[4]));
  record->assign(5 + payload, '\0');
  std::memcpy(record->data(), header, 5);
  if (payload != 0 && !ReadExactSocket(socket_handle, record->data() + 5, static_cast<int>(payload))) {
    return false;
  }
  return true;
}

bool SendAllSocket(SOCKET socket_handle, const char* data, std::size_t size) {
  std::size_t sent = 0;
  while (sent < size) {
    const int n = ::send(socket_handle, data + sent, static_cast<int>(size - sent), 0);
    if (n <= 0) {
      return false;
    }
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

struct ServerScript {
  std::vector<std::string> payloads;  // 依次发送的明文
  bool coalesce{false};               // true：所有记录拼进一次 send（模拟多 record 粘连）
  DWORD delay_before_send_ms{0};      // 每次 send 前延迟（模拟慢发送）
  bool idle_after_handshake{false};   // 握手后不发不关（用于 Timeout）
  bool close_after_send{true};
};

class LoopbackServer {
 public:
  LoopbackServer(PCCERT_CONTEXT cert, ServerScript script) : cert_(cert), script_(std::move(script)) {}

  ~LoopbackServer() { Join(); }

  bool Start() {
    listen_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_ == INVALID_SOCKET) {
      return false;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(listen_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(listen_, 1) != 0) {
      return false;
    }
    int length = sizeof(addr);
    if (::getsockname(listen_, reinterpret_cast<sockaddr*>(&addr), &length) != 0) {
      return false;
    }
    port_ = ::ntohs(addr.sin_port);
    thread_ = std::thread([this] { Run(); });
    return true;
  }

  std::uint16_t port() const { return port_; }

  void Join() {
    if (thread_.joinable()) {
      thread_.join();
    }
    if (listen_ != INVALID_SOCKET) {
      ::closesocket(listen_);
      listen_ = INVALID_SOCKET;
    }
  }

  std::string server_version() const { return server_version_; }

 private:
  void Run() {
    SOCKET client = ::accept(listen_, nullptr, nullptr);
    if (client == INVALID_SOCKET) {
      return;
    }
    DWORD timeout_ms = 5000;
    (void)::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms),
                       sizeof(timeout_ms));
    (void)::setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms),
                       sizeof(timeout_ms));

    CredHandle cred{};
    const SECURITY_STATUS cred_status = AcquireServerCredential(cert_, &cred);
    if (cred_status != SEC_E_OK) {
      std::fprintf(stderr, "server: AcquireCredentialsHandle 失败 0x%08lX\n",
                   static_cast<unsigned long>(cred_status));
      ::closesocket(client);
      return;
    }
    CtxtHandle ctx{};
    bool have_context = false;
    if (!Handshake(client, &cred, &ctx, &have_context)) {
      if (have_context) {
        (void)::DeleteSecurityContext(&ctx);
      }
      (void)::FreeCredentialsHandle(&cred);
      ::closesocket(client);
      return;
    }

    server_version_ = QueryVersion(&ctx);
    SecPkgContext_StreamSizes sizes{};
    if (::QueryContextAttributesW(&ctx, SECPKG_ATTR_STREAM_SIZES, &sizes) == SEC_E_OK) {
      if (!script_.idle_after_handshake) {
        SendScript(client, &ctx, sizes);
        if (!script_.close_after_send) {
          // 等客户端关闭（读取直到错误），避免服务端先关造成客户端读到 RST。
          char sink[512];
          while (::recv(client, sink, sizeof(sink), 0) > 0) {
          }
        }
      } else {
        // 保持连接但不发数据：客户端必须得到 Timeout（而不是 IoError/挂死）。
        char sink[64];
        while (::recv(client, sink, sizeof(sink), 0) > 0) {
        }
      }
    }
    (void)::DeleteSecurityContext(&ctx);
    (void)::FreeCredentialsHandle(&cred);
    ::closesocket(client);
  }

  bool Handshake(SOCKET client, CredHandle* cred, CtxtHandle* ctx, bool* have_context) {
    std::vector<char> record;
    bool first = true;
    for (int iteration = 0; iteration < 64; ++iteration) {
      // 服务端必须先拿到 ClientHello 才有上下文可建；Schannel 在无输入时返回
      // SEC_E_INCOMPLETE_MESSAGE 且*不*创建句柄，此时仍算 first。
      if (record.empty()) {
        if (!ReadRecordSocket(client, &record)) {
          return false;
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
          cred, first ? nullptr : ctx, &in_desc,
          ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT | ASC_REQ_CONFIDENTIALITY | ASC_REQ_STREAM |
              ASC_REQ_EXTENDED_ERROR | ASC_REQ_ALLOCATE_MEMORY,
          SECURITY_NATIVE_DREP, first ? ctx : nullptr, &out_desc, &out_flags, &expiry);
      if (status == SEC_E_OK || status == SEC_I_CONTINUE_NEEDED) {
        first = false;
        *have_context = true;
      }
      if (out_buffer.pvBuffer != nullptr) {
        if (script_.delay_before_send_ms != 0) {
          // 慢发送注入点：握手输出也延迟，才能让"总 deadline 不被重置"真正被测到。
          std::this_thread::sleep_for(std::chrono::milliseconds(script_.delay_before_send_ms));
        }
        const bool sent =
            SendAllSocket(client, static_cast<const char*>(out_buffer.pvBuffer), out_buffer.cbBuffer);
        ::FreeContextBuffer(out_buffer.pvBuffer);
        if (!sent) {
          return false;
        }
      }
      if (status == SEC_E_OK) {
        return true;
      }
      if (status == SEC_I_CONTINUE_NEEDED) {
        record.clear();
        continue;
      }
      if (status == SEC_E_INCOMPLETE_MESSAGE) {
        std::vector<char> more;
        if (!ReadRecordSocket(client, &more)) {
          return false;
        }
        record.insert(record.end(), more.begin(), more.end());
        continue;
      }
      std::fprintf(stderr, "server: AcceptSecurityContext 失败 0x%08lX\n",
                   static_cast<unsigned long>(status));
      return false;
    }
    return false;
  }

  std::string QueryVersion(CtxtHandle* ctx) {
    SecPkgContext_ConnectionInfo info{};
    if (::QueryContextAttributesW(ctx, SECPKG_ATTR_CONNECTION_INFO, &info) != SEC_E_OK) {
      return std::string();
    }
    if (info.dwProtocol == SP_PROT_TLS1_3_SERVER || info.dwProtocol == SP_PROT_TLS1_3_CLIENT) {
      return "1.3";
    }
    if (info.dwProtocol == SP_PROT_TLS1_2_SERVER || info.dwProtocol == SP_PROT_TLS1_2_CLIENT) {
      return "1.2-legacy";
    }
    return std::string();
  }

  void SendScript(SOCKET client, CtxtHandle* ctx, const SecPkgContext_StreamSizes& sizes) {
    if (script_.delay_before_send_ms != 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(script_.delay_before_send_ms));
    }
    std::vector<char> wire;
    for (const std::string& payload : script_.payloads) {
      AppendRecords(ctx, sizes, payload, &wire);
      if (!script_.coalesce) {
        if (!SendAllSocket(client, wire.data(), wire.size())) {
          return;
        }
        wire.clear();
      }
    }
    if (!wire.empty()) {
      (void)SendAllSocket(client, wire.data(), wire.size());
    }
  }

  static void AppendRecords(CtxtHandle* ctx, const SecPkgContext_StreamSizes& sizes,
                            const std::string& payload, std::vector<char>* wire) {
    std::size_t offset = 0;
    do {
      const std::size_t chunk = std::min<std::size_t>(payload.size() - offset, sizes.cbMaximumMessage);
      std::vector<char> buffer(static_cast<std::size_t>(sizes.cbHeader) + chunk +
                                   static_cast<std::size_t>(sizes.cbTrailer),
                               0);
      if (chunk != 0) {
        std::memcpy(buffer.data() + sizes.cbHeader, payload.data() + offset, chunk);
      }
      SecBuffer buffers[4]{};
      buffers[0].BufferType = SECBUFFER_STREAM_HEADER;
      buffers[0].pvBuffer = buffer.data();
      buffers[0].cbBuffer = sizes.cbHeader;
      buffers[1].BufferType = SECBUFFER_DATA;
      buffers[1].pvBuffer = buffer.data() + sizes.cbHeader;
      buffers[1].cbBuffer = static_cast<unsigned long>(chunk);
      buffers[2].BufferType = SECBUFFER_STREAM_TRAILER;
      buffers[2].pvBuffer = buffer.data() + sizes.cbHeader + chunk;
      buffers[2].cbBuffer = sizes.cbTrailer;
      buffers[3].BufferType = SECBUFFER_EMPTY;
      SecBufferDesc desc{SECBUFFER_VERSION, 4, buffers};
      if (::EncryptMessage(ctx, 0, &desc, 0) != SEC_E_OK) {
        return;
      }
      const std::size_t total = static_cast<std::size_t>(buffers[0].cbBuffer) +
                                static_cast<std::size_t>(buffers[1].cbBuffer) +
                                static_cast<std::size_t>(buffers[2].cbBuffer);
      wire->insert(wire->end(), buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(total));
      offset += chunk;
    } while (offset < payload.size());
  }

  PCCERT_CONTEXT cert_{nullptr};
  ServerScript script_;
  SOCKET listen_{INVALID_SOCKET};
  std::uint16_t port_{0};
  std::thread thread_;
  std::string server_version_;
};

// ---------------------------------------------------------------------------
// 3) 分片客户端
// ---------------------------------------------------------------------------

// 每次 Recv 最多向底层要 N 字节。chunk=1 就是"逐字节到达"，
// 用来确定性复现记录头/记录体跨 TCP 段的情况（真实网络里这是常态）。
class FragmentingSocket final : public Socket {
 public:
  FragmentingSocket(Socket* inner, std::size_t chunk) : inner_(inner), chunk_(chunk) {}

  Status Send(nycdesk::ByteSpan data) override { return inner_->Send(data); }

  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    if (chunk_ != 0 && cap > chunk_) {
      cap = chunk_;
    }
    return inner_->Recv(out, cap, got);
  }

  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    return inner_->SetTimeout(recv_ms, send_ms);
  }

  Status SetNoDelay(bool enabled) override { return inner_->SetNoDelay(enabled); }
  Status SetKeepAlive(bool enabled) override { return inner_->SetKeepAlive(enabled); }
  void Close() override { inner_->Close(); }

 private:
  Socket* inner_;
  std::size_t chunk_;
};

struct ClientConnection {
  std::unique_ptr<Socket> raw;  // 真实 TCP（由 TlsSocket 接管）
  std::unique_ptr<TlsSocket> tls;
};

bool ConnectClient(std::uint16_t port, std::size_t fragment_chunk, const std::string& pin,
                   std::uint32_t handshake_timeout_ms, ClientConnection* out, Status* status) {
  Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "127.0.0.1");
  endpoint.port = port;
  Socket* tcp = nullptr;
  Status dial = nycdesk::transport::Dial(endpoint, 3000, &tcp);
  if (!nycdesk::IsOk(dial) || tcp == nullptr) {
    if (status != nullptr) {
      *status = dial;
    }
    return false;
  }
  TlsProvider* provider = nullptr;
  if (!nycdesk::IsOk(nycdesk::transport::CreateTlsProvider(&provider)) || provider == nullptr) {
    tcp->Close();
    delete tcp;
    if (status != nullptr) {
      *status = Status::Internal;
    }
    return false;
  }
  std::unique_ptr<Socket> tcp_owner(tcp);
  if (fragment_chunk != 0) {
    tcp_owner = std::make_unique<FragmentingSocket>(tcp_owner.release(), fragment_chunk);
  }
  auto tls = std::make_unique<TlsSocket>(std::move(tcp_owner), std::unique_ptr<TlsProvider>(provider));
  const Status handshake = tls->Handshake("127.0.0.1", pin, handshake_timeout_ms);
  if (status != nullptr) {
    *status = handshake;
  }
  if (!nycdesk::IsOk(handshake)) {
    tls->Close();
    return false;
  }
  out->tls = std::move(tls);
  return true;
}

std::string ReadExactly(TlsSocket* tls, std::size_t expected, std::size_t cap, bool* ok) {
  std::string received;
  received.reserve(expected);
  std::vector<char> buffer(cap, 0);
  while (received.size() < expected) {
    std::size_t got = 0;
    const Status status = tls->Recv(buffer.data(), buffer.size(), &got);
    if (!nycdesk::IsOk(status) || got == 0) {
      *ok = false;
      return received;
    }
    received.append(buffer.data(), got);
  }
  *ok = true;
  return received;
}

// ---------------------------------------------------------------------------
// 4) 用例（main 内联，便于共享同一张测试证书）
// ---------------------------------------------------------------------------

}  // namespace

int main() {
  WSADATA wsa{};
  if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    std::fprintf(stderr, "tls_loopback: WSAStartup 失败\n");
    return 2;
  }
  TestCertificate cert;
  // Schannel 服务端凭据只接受 KEY_PROV_INFO 指向的**持久**容器（实测：临时 CNG 句柄与
  // PKCS12_NO_PERSIST_KEY 的 KEY_CONTEXT 都得到 SEC_E_NO_CREDENTIALS）。
  // 因此建一个按进程号唯一的命名容器，析构时 NCryptDeleteKey 删除，测试不留痕迹。
  const std::wstring container_name = L"NYCDeskW16b-" + std::to_wstring(::GetCurrentProcessId());
  if (!CreateSelfSignedCertificate(&cert, container_name) || cert.cert == nullptr) {
    std::fprintf(stderr,
                 "tls_loopback: 无法生成测试证书（需要能写用户密钥容器；"
                 "本机对该路径下进程可能被禁止，详见 reports/evidence/w1-6b 的说明）\n");
    ::WSACleanup();
    return 3;
  }
  const std::string pin = SpkiPinHex(cert.cert);
  if (pin.size() != 64) {
    std::fprintf(stderr, "tls_loopback: pin 计算失败\n");
    ::WSACleanup();
    return 3;
  }

  // 1) 逐字节读记录头
  {
    ServerScript script;
    script.payloads = {"header-fragment-ok"};
    LoopbackServer server(cert.cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 1, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      const std::string data = ReadExactly(client.tls.get(), 18, 5, &ok);
      CHECK(ok);
      CHECK(data == "header-fragment-ok");
      client.tls->Close();
    }
    server.Join();
  }

  // 2) 记录体分片
  {
    ServerScript script;
    std::string payload;
    payload.reserve(1000);
    for (int index = 0; index < 1000; ++index) {
      payload.push_back(static_cast<char>('a' + (index % 26)));
    }
    script.payloads = {payload};
    LoopbackServer server(cert.cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 3, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      const std::string data = ReadExactly(client.tls.get(), payload.size(), 64, &ok);
      CHECK(ok);
      CHECK(data == payload);
      client.tls->Close();
    }
    server.Join();
  }

  // 3+4) 多 record 粘连 & 第二条记录完整（等价 SECBUFFER_EXTRA 不丢明文）
  {
    ServerScript script;
    script.payloads = {"first-record", "second-record"};
    script.coalesce = true;
    LoopbackServer server(cert.cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      const std::string data = ReadExactly(client.tls.get(), 25, 256, &ok);
      CHECK(ok);
      CHECK(data == "first-recordsecond-record");
      // 读完两条记录后对端已关闭：下一次读必须是 IoError（不是 Timeout）。
      char extra = 0;
      std::size_t got = 0;
      const Status after = client.tls->Recv(&extra, 1, &got);
      CHECK(after == Status::IoError);
      client.tls->Close();
    }
    server.Join();
  }

  // 5) 接收缓冲小于明文长度
  {
    ServerScript script;
    std::string payload;
    payload.reserve(4096);
    for (int index = 0; index < 4096; ++index) {
      payload.push_back(static_cast<char>('A' + (index % 26)));
    }
    script.payloads = {payload};
    LoopbackServer server(cert.cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      const std::string data = ReadExactly(client.tls.get(), payload.size(), 7, &ok);
      CHECK(ok);
      CHECK(data == payload);
      client.tls->Close();
    }
    server.Join();
  }

  // 5b) 零长应用数据记录：不报错、不丢后续记录
  {
    ServerScript script;
    script.payloads = {"", "after-empty"};
    LoopbackServer server(cert.cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      const std::string data = ReadExactly(client.tls.get(), 11, 3, &ok);
      CHECK(ok);
      CHECK(data == "after-empty");
      client.tls->Close();
    }
    server.Join();
  }

  // 5c) 最大记录（16 KiB 明文）配小接收缓冲：跨越多次 Recv 仍按序完整
  {
    ServerScript script;
    const std::string payload(16 * 1024, 'Z');
    script.payloads = {payload};
    LoopbackServer server(cert.cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      const std::string data = ReadExactly(client.tls.get(), payload.size(), 100, &ok);
      CHECK(ok);
      CHECK(data == payload);
      client.tls->Close();
    }
    server.Join();
  }

  // 6) 慢发送不重置总 deadline
  {
    ServerScript script;
    script.payloads = {"slow"};
    script.delay_before_send_ms = 150;
    LoopbackServer server(cert.cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Ok;
    const auto start = std::chrono::steady_clock::now();
    const bool connected = ConnectClient(server.port(), 0, pin, 100, &client, &status);
    const std::uint32_t elapsed = ElapsedMs(start);
    CHECK(!connected);
    CHECK(status == Status::Timeout);
    // 若每轮重置超时，这里会退化成"等到服务端 150ms 后再继续"，最终握手成功；
    // 断言必须在预算量级内返回（给 CI 留 1s 余量，但不接受无限等待）。
    CHECK(elapsed < 1500);
    server.Join();
  }

  // 7a) 空闲 = Timeout（不是 IoError）
  {
    ServerScript script;
    script.idle_after_handshake = true;
    script.close_after_send = false;
    LoopbackServer server(cert.cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      CHECK(client.tls->SetTimeout(80, 0) == Status::Ok);
      char byte = 0;
      std::size_t got = 0;
      const auto start = std::chrono::steady_clock::now();
      const Status idle = client.tls->Recv(&byte, 1, &got);
      const std::uint32_t elapsed = ElapsedMs(start);
      CHECK(idle == Status::Timeout);
      CHECK(elapsed >= 60);
      CHECK(elapsed < 1000);
      client.tls->Close();
    }
    server.Join();
  }

  // 7b) 对端关闭 = IoError（与 Timeout 可区分）
  {
    ServerScript script;
    script.payloads = {"x"};
    LoopbackServer server(cert.cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      bool ok = false;
      CHECK(ReadExactly(client.tls.get(), 1, 8, &ok) == "x");
      CHECK(ok);
      (void)client.tls->SetTimeout(500, 0);
      char byte = 0;
      std::size_t got = 0;
      CHECK(client.tls->Recv(&byte, 1, &got) == Status::IoError);
      client.tls->Close();
    }
    server.Join();
  }

  // 8) R-10：pin 不符在握手内部失败
  {
    ServerScript script;
    script.payloads = {"never"};
    script.close_after_send = true;
    LoopbackServer server(cert.cert, script);
    CHECK(server.Start());
    const std::string wrong_pin(64, '0');
    ClientConnection client;
    Status status = Status::Ok;
    const auto start = std::chrono::steady_clock::now();
    CHECK(!ConnectClient(server.port(), 0, wrong_pin, 5000, &client, &status));
    const std::uint32_t elapsed = ElapsedMs(start);
    CHECK(status == Status::IoError);
    CHECK(elapsed < 5000);
    CHECK(client.tls == nullptr);
    server.Join();
  }

  // 9) 协商版本：客户端与服务端必须一致（1.3 本机；1.2-legacy 由 1809 实机证据覆盖）
  {
    ServerScript script;
    script.payloads = {"version"};
    LoopbackServer server(cert.cert, script);
    CHECK(server.Start());
    ClientConnection client;
    Status status = Status::Internal;
    CHECK(ConnectClient(server.port(), 0, pin, 5000, &client, &status));
    if (client.tls != nullptr) {
      const std::string client_version(client.tls->negotiated_version());
      CHECK(!client_version.empty());
      bool ok = false;
      (void)ReadExactly(client.tls.get(), 7, 32, &ok);
      client.tls->Close();
      server.Join();
      const std::string server_version = server.server_version();
      CHECK(!server_version.empty());
      CHECK(client_version == server_version);
      std::printf("tls_loopback: negotiated=%s\n", client_version.c_str());
    } else {
      server.Join();
    }
  }

  ::WSACleanup();
  if (g_failures != 0) {
    std::fprintf(stderr, "tls_loopback: FAIL failures=%d\n", g_failures);
    return 1;
  }
  std::printf("tls_loopback: PASS 11/11\n");
  return 0;
}
