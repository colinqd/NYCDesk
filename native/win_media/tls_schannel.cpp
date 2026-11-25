// TLS 客户端传输实现（Windows Schannel/SSPI）：1.3 优先，旧 Schannel 回退 1.2-legacy。
//
// 本文件实现两个契约（W1.4 拆分，均声明在 common）：
//   1. `transport/tls_provider.hpp` 的 `TlsProvider` —— 握手 / 加密流 / 协商版本 / 对端 SPKI pin；
//      以及平台工厂 `CreateTlsProvider`。
//   2. `transport/tls.hpp` 的 `DialTls` —— 建 TCP + 建 provider + 握手 + 交出 TlsSocket 的便捷函数。
// 拆分的意义：会话层只认识 `TlsSocket`（本身是 Socket），Linux/Android 换实现时不用改会话层。
//
// 与 tests/spike/tls_lib/schannel_client_tls13.cpp 的关系：本文件是它的产品化版本，
// 但**不接受**"跳过证书校验"：spike 用 SCH_CRED_MANUAL_CRED_VALIDATION 只是为了跑通，
// 这里保留 MANUAL_CRED_VALIDATION 以支持自签开发证书，同时**必须**在握手内部自己做
// SPKI SHA-256 pin 校验（没有合法 pin 就握手失败）。这样自签场景不必关校验，
// 生产场景仍可把叶子公钥固定住。
//
// 版本强制的两个落点（两条路径都必须走，报告里引用这两处）：
//   1. 凭据构造：
//      首选 SCH_CREDENTIALS(v5) + grbitDisabledProtocols 禁掉 1.2 及以下（= 只许 1.3）；
//      仅当 AcquireCredentialsHandle 返回 0x80090331/0x8009030E（本机 Schannel 无 1.3，
//      Win10 1809/Server 2019）时，才用 SCHANNEL_CRED + SP_PROT_TLS1_2_CLIENT +
//      SCH_USE_STRONG_CRYPTO 重试（D-026）。
//   2. 握手后复核：QueryContextAttributes(CONNECTION_INFO) 的 dwProtocol 必须等于
//      该路径的预期版本（1.3 → SP_PROT_TLS1_3_CLIENT；legacy → SP_PROT_TLS1_2_CLIENT），
//      否则断开。
//
// 记录层 I/O 全部走 `transport::Socket`（而不是裸 SOCKET）：这样握手/解密循环可以用
// 内存 FakeSocket 单测，平台之间也不会各写一套 select。所有等待共享同一个 `Deadline`。

#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS  // 见 spike：开关打开后 SCH_CREDENTIALS/TLS_PARAMETERS 才可见

#include <windows.h>
// SCHANNEL_USE_BLACKLISTS 要求 UNICODE_STRING 先可见，所以 winternl.h 必须在 schannel.h 之前。
#include <winternl.h>

#include <schannel.h>
#include <security.h>
#include <sspi.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace nycdesk {
namespace transport {
namespace {

constexpr DWORD kDisabledProtocols =
    static_cast<DWORD>(SP_PROT_PCT1 | SP_PROT_SSL2 | SP_PROT_SSL3 | SP_PROT_TLS1_0 | SP_PROT_TLS1_1 |
                       SP_PROT_TLS1_2 | SP_PROT_DTLS1_0 | SP_PROT_DTLS1_2);

enum class ReadOutcome { Ok, Timeout, Error };

// 精确读满 need 字节。超时与链路错误必须区分：前者是正常的空轮询/预算用尽，
// 后者意味着必须断开（诊断文本也不同）。
ReadOutcome ReadExact(Socket* tcp, char* dest, std::size_t need, Deadline deadline) {
  std::size_t got = 0;
  while (got < need) {
    const std::uint32_t remaining_ms = deadline.RemainingMs();
    if (remaining_ms == 0) {
      return ReadOutcome::Timeout;
    }
    (void)tcp->SetTimeout(remaining_ms, 0);
    std::size_t chunk = 0;
    const Status status = tcp->Recv(dest + got, need - got, &chunk);
    if (status == Status::Timeout) {
      return ReadOutcome::Timeout;
    }
    if (!IsOk(status)) {
      return ReadOutcome::Error;
    }
    got += chunk;
  }
  return ReadOutcome::Ok;
}

// 握手期间必须**一次只读一条完整的 TLS 记录**。
// 原因：InitializeSecurityContext 成功时不会告诉我们它消费了多少字节；如果一次
// recv 把 Finished 与紧随其后的 post-handshake NewSessionTicket（Go 服务端默认会发）
// 读进同一个缓冲区，那么"清空/保留"两种做法都会破坏记录边界 ——
// 保留会把已消费的字节再喂给 DecryptMessage（SEC_E_DECRYPT_FAILURE），
// 清空则可能丢掉一条记录的前半截。按 5 字节记录头 + 声明长度精确读取即可绕开。
ReadOutcome ReadRecord(Socket* tcp, std::vector<char>* pending, Deadline deadline) {
  char header[5] = {0};
  const ReadOutcome header_outcome = ReadExact(tcp, header, sizeof(header), deadline);
  if (header_outcome != ReadOutcome::Ok) {
    return header_outcome;
  }
  const std::size_t payload =
      (static_cast<std::size_t>(static_cast<unsigned char>(header[3])) << 8) |
      static_cast<std::size_t>(static_cast<unsigned char>(header[4]));
  std::vector<char> record(5 + payload);
  std::memcpy(record.data(), header, sizeof(header));
  if (payload != 0) {
    const ReadOutcome body_outcome = ReadExact(tcp, record.data() + 5, payload, deadline);
    if (body_outcome != ReadOutcome::Ok) {
      return body_outcome;
    }
  }
  pending->swap(record);
  return ReadOutcome::Ok;
}

// 全量发送或失败。Socket::Send 已保证"全量或错误"，这里只负责把剩余预算交给它。
bool SendAll(Socket* tcp, const char* data, std::size_t size, Deadline deadline) {
  if (size == 0) {
    return true;
  }
  const std::uint32_t remaining_ms = deadline.RemainingMs();
  if (remaining_ms == 0) {
    return false;
  }
  (void)tcp->SetTimeout(0, remaining_ms);
  return IsOk(tcp->Send(MakeSpan(reinterpret_cast<const std::uint8_t*>(data), size)));
}

// 读当前可读的字节（可能 0 字节）。Timeout 与 Error 分开报，调用方据此决定重试还是断开。
ReadOutcome ReadRaw(Socket* tcp, std::vector<char>* buffer, Deadline deadline) {
  const std::uint32_t remaining_ms = deadline.RemainingMs();
  if (remaining_ms == 0) {
    return ReadOutcome::Timeout;
  }
  (void)tcp->SetTimeout(remaining_ms, 0);
  char chunk[16384];
  std::size_t got = 0;
  const Status status = tcp->Recv(chunk, sizeof(chunk), &got);
  if (status == Status::Timeout) {
    return ReadOutcome::Timeout;
  }
  if (!IsOk(status)) {
    return ReadOutcome::Error;
  }
  if (got != 0) {
    buffer->insert(buffer->end(), chunk, chunk + got);
  }
  return ReadOutcome::Ok;
}

// 64 位 hex → 32 字节。只接受十六进制，长度必须 64；任何偏差都返回 false。
bool ParsePinHex(std::string_view text, std::vector<std::uint8_t>* out) {
  if (text.size() != 64) {
    return false;
  }
  out->clear();
  out->reserve(32);
  for (std::size_t index = 0; index < text.size(); index += 2) {
    auto nibble = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return -1;
    };
    const int high = nibble(text[index]);
    const int low = nibble(text[index + 1]);
    if (high < 0 || low < 0) {
      return false;
    }
    out->push_back(static_cast<std::uint8_t>((high << 4) | low));
  }
  return true;
}

std::string HexFromBytes(const std::vector<std::uint8_t>& bytes) {
  static const char kHex[] = "0123456789abcdef";
  std::string text;
  text.reserve(bytes.size() * 2);
  for (const std::uint8_t value : bytes) {
    text.push_back(kHex[value >> 4]);
    text.push_back(kHex[value & 0x0F]);
  }
  return text;
}

// 对端叶子证书的 SubjectPublicKeyInfo DER 做 SHA-256（与 Go secure.FingerprintSPKI 同口径）。
bool SpkiSha256(PCCERT_CONTEXT cert, std::vector<std::uint8_t>* digest) {
  if (cert == nullptr || digest == nullptr) {
    return false;
  }
  DWORD size = 0;
  if (!CryptEncodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, X509_PUBLIC_KEY_INFO,
                           &cert->pCertInfo->SubjectPublicKeyInfo, 0, nullptr, nullptr, &size)) {
    return false;
  }
  std::vector<std::uint8_t> der(size);
  if (!CryptEncodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, X509_PUBLIC_KEY_INFO,
                           &cert->pCertInfo->SubjectPublicKeyInfo, 0, nullptr, der.data(), &size)) {
    return false;
  }
  const crypto::Sha256Digest hashed = crypto::Sha256(MakeSpan(der.data(), der.size()));
  digest->assign(hashed.begin(), hashed.end());
  return true;
}

// 首选凭据：SCH_CREDENTIALS(v5) 只启用 TLS 1.3（1.2 及以下全在黑名单里）。
SECURITY_STATUS AcquireModernCredential(CredHandle* cred) {
  SCH_CREDENTIALS modern{};
  TLS_PARAMETERS tls_parameters{};
  modern.dwVersion = SCH_CREDENTIALS_VERSION;
  modern.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_SERVERNAME_CHECK;
  tls_parameters.grbitDisabledProtocols = kDisabledProtocols;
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
  SchannelTlsProvider() = default;
  ~SchannelTlsProvider() override { Close(); }

  Status Handshake(Socket* tcp, const char* target_name, std::string_view expected_spki_pin_sha256_hex,
                   std::uint32_t timeout_ms) override {
    if (tcp == nullptr || target_name == nullptr) {
      return Status::InvalidArgument;
    }
    std::lock_guard<std::mutex> guard(mu_);
    if (handshaken_) {
      return Status::InvalidArgument;  // 只允许握手一次，避免复用安全上下文
    }
    std::vector<std::uint8_t> expected_pin;
    if (!ParsePinHex(expected_spki_pin_sha256_hex, &expected_pin)) {
      std::fprintf(stderr, "tls: pin 必须是 64 位 hex（SPKI SHA-256），收到 %zu 字符\n",
                   expected_spki_pin_sha256_hex.size());
      return Status::InvalidArgument;
    }
    tcp_ = tcp;
    const std::uint32_t total_ms = timeout_ms == 0 ? 5000u : timeout_ms;
    const Deadline deadline = Deadline::AfterMillis(total_ms);

    // 版本落点 1：先要 1.3-only 凭据；仅当本机 Schannel 无 1.3 时回退 1.2-legacy（D-026）。
    CredHandle cred{};
    bool legacy_tls12 = false;
    SECURITY_STATUS status = AcquireModernCredential(&cred);
    if (status == SEC_E_ALGORITHM_MISMATCH || status == SEC_E_NO_CREDENTIALS) {
      std::fprintf(stderr,
                   "tls: 本机 Schannel 无 TLS 1.3（0x%08lX，Win10 1903 之前 / Server 2019）；"
                   "回退 TLS 1.2 强加密，仍强制 SPKI pin\n",
                   static_cast<unsigned long>(status));
      legacy_tls12 = true;
      status = AcquireLegacyCredential(&cred);
    }
    if (status != SEC_E_OK) {
      std::fprintf(stderr, "tls: AcquireCredentialsHandle 失败 0x%08lX\n", static_cast<unsigned long>(status));
      return Status::IoError;
    }
    cred_ = cred;
    have_cred_ = true;

    const char* const mode = legacy_tls12 ? "1.2-legacy" : "1.3";
    wchar_t wide_target[128] = {0};
    if (::MultiByteToWideChar(CP_UTF8, 0, target_name, -1, wide_target,
                              static_cast<int>(sizeof(wide_target) / sizeof(wide_target[0]))) <= 0) {
      wide_target[0] = L'\0';
    }
    const Status handshake_status = RunHandshake(tcp, &cred_, &ctx_, &pending_, wide_target, deadline);
    // InitializeSecurityContext 的第一步就初始化了 ctx；后续任何失败都要配对 DeleteSecurityContext。
    context_started_ = true;
    if (!IsOk(handshake_status)) {
      std::fprintf(stderr, "tls: %s（mode=%s）\n", handshake_status == Status::Timeout ? "握手超时" : "握手失败",
                   mode);
      CleanupLocked();
      return handshake_status;
    }

    // 版本落点 2：协商结果复核。1.3 路径拒绝任何降级；1.2-legacy 路径只接受 1.2。
    // 配置被误读、或对端改走别的版本时，这里是唯一能阻止连接继续的地方。
    const DWORD expected_protocol = legacy_tls12 ? SP_PROT_TLS1_2_CLIENT : SP_PROT_TLS1_3_CLIENT;
    SecPkgContext_ConnectionInfo info{};
    if (::QueryContextAttributesW(&ctx_, SECPKG_ATTR_CONNECTION_INFO, &info) != SEC_E_OK ||
        info.dwProtocol != expected_protocol) {
      std::fprintf(stderr, "tls: 协商版本 0x%08lX 与预期（%s）不符，拒绝\n",
                   static_cast<unsigned long>(info.dwProtocol), legacy_tls12 ? "TLS 1.2" : "TLS 1.3");
      CleanupLocked();
      return Status::IoError;
    }

    // 身份：两条路径共用同一套 SPKI pin 校验（证书认证不因版本回退而放松）。
    // pin 不匹配必须在**握手内部**失败：调用方没有机会"忘了比较"。
    PCCERT_CONTEXT peer = nullptr;
    if (::QueryContextAttributesW(&ctx_, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &peer) != SEC_E_OK || peer == nullptr) {
      std::fprintf(stderr, "tls: 取不到对端证书\n");
      CleanupLocked();
      return Status::IoError;
    }
    std::vector<std::uint8_t> actual_pin;
    const bool hashed = SpkiSha256(peer, &actual_pin);
    (void)::CertFreeCertificateContext(peer);
    if (!hashed || !crypto::ConstantTimeEqual(MakeSpan(actual_pin.data(), actual_pin.size()),
                                              MakeSpan(expected_pin.data(), expected_pin.size()))) {
      std::fprintf(stderr, "tls: SPKI pin 不匹配（TLS_PIN_MISMATCH）\n");
      CleanupLocked();
      return Status::IoError;
    }

    SecPkgContext_StreamSizes sizes{};
    if (::QueryContextAttributesW(&ctx_, SECPKG_ATTR_STREAM_SIZES, &sizes) != SEC_E_OK) {
      std::fprintf(stderr, "tls: 取不到流参数\n");
      CleanupLocked();
      return Status::IoError;
    }
    sizes_ = sizes;
    negotiated_version_ = mode;
    peer_pin_ = HexFromBytes(actual_pin);
    handshaken_ = true;
    return Status::Ok;
  }

  Status Write(ByteSpan data) override {
    std::lock_guard<std::mutex> guard(mu_);
    if (!handshaken_ || tcp_ == nullptr) {
      return Status::IoError;
    }
    std::size_t offset = 0;
    while (offset < data.size) {
      const std::size_t chunk = std::min<std::size_t>(data.size - offset, sizes_.cbMaximumMessage);
      if (!SendChunkLocked(data.data + offset, chunk)) {
        return Status::IoError;
      }
      offset += chunk;
    }
    return Status::Ok;
  }

  Status Read(void* out, std::size_t cap, std::size_t* got) override {
    if (out == nullptr || got == nullptr) {
      return Status::InvalidArgument;
    }
    *got = 0;
    std::lock_guard<std::mutex> guard(mu_);
    if (!handshaken_ || tcp_ == nullptr) {
      return Status::IoError;
    }
    if (cap == 0) {
      return Status::Ok;
    }
    if (!plain_.empty()) {
      const std::size_t take = std::min<std::size_t>(cap, plain_.size());
      std::memcpy(out, plain_.data(), take);
      plain_.erase(plain_.begin(), plain_.begin() + static_cast<std::ptrdiff_t>(take));
      *got = take;
      return Status::Ok;
    }
    return DecryptLocked(out, cap, got);
  }

  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    std::lock_guard<std::mutex> guard(mu_);
    recv_timeout_ms_ = recv_ms;
    send_timeout_ms_ = send_ms == 0 ? 30000u : send_ms;
    return Status::Ok;
  }

  std::string_view NegotiatedVersion() const override { return negotiated_version_; }

  std::string_view PeerPin() const override { return peer_pin_; }

  void Close() override {
    std::lock_guard<std::mutex> guard(mu_);
    CleanupLocked();
    tcp_ = nullptr;
    handshaken_ = false;
    negotiated_version_.clear();
    peer_pin_.clear();
  }

 private:
  void CleanupLocked() {
    if (context_started_) {
      (void)::DeleteSecurityContext(&ctx_);
      context_started_ = false;
    }
    if (have_cred_) {
      (void)::FreeCredentialsHandle(&cred_);
      have_cred_ = false;
    }
    pending_.clear();
    plain_.clear();
    handshaken_ = false;
  }

  bool SendChunkLocked(const std::uint8_t* data, std::size_t size) {
    const std::size_t header = sizes_.cbHeader;
    const std::size_t trailer = sizes_.cbTrailer;
    std::vector<char> buffer(header + size + trailer, 0);
    std::memcpy(buffer.data() + header, data, size);

    SecBuffer buffers[4]{};
    buffers[0].BufferType = SECBUFFER_STREAM_HEADER;
    buffers[0].pvBuffer = buffer.data();
    buffers[0].cbBuffer = static_cast<unsigned long>(header);
    buffers[1].BufferType = SECBUFFER_DATA;
    buffers[1].pvBuffer = buffer.data() + header;
    buffers[1].cbBuffer = static_cast<unsigned long>(size);
    buffers[2].BufferType = SECBUFFER_STREAM_TRAILER;
    buffers[2].pvBuffer = buffer.data() + header + size;
    buffers[2].cbBuffer = static_cast<unsigned long>(trailer);
    buffers[3].BufferType = SECBUFFER_EMPTY;
    SecBufferDesc desc{SECBUFFER_VERSION, 4, buffers};

    if (::EncryptMessage(&ctx_, 0, &desc, 0) != SEC_E_OK) {
      return false;
    }
    const std::size_t total = static_cast<std::size_t>(buffers[0].cbBuffer) +
                              static_cast<std::size_t>(buffers[1].cbBuffer) +
                              static_cast<std::size_t>(buffers[2].cbBuffer);
    return SendAll(tcp_, buffer.data(), total, Deadline::AfterMillis(send_timeout_ms_));
  }

  Status DecryptLocked(void* out, std::size_t cap, std::size_t* got) {
    const Deadline deadline = Deadline::AfterMillis(recv_timeout_ms_);
    for (int attempt = 0; attempt < 64; ++attempt) {
      if (pending_.empty()) {
        const ReadOutcome outcome = ReadRecord(tcp_, &pending_, deadline);
        if (outcome == ReadOutcome::Timeout) {
          std::fprintf(stderr, "tls: 等待记录超时\n");
          return Status::Timeout;
        }
        if (outcome != ReadOutcome::Ok) {
          std::fprintf(stderr, "tls: 读记录失败（对端关闭或 socket error）\n");
          return Status::IoError;
        }
      }
      if (!pending_.empty()) {
        SecBuffer buffers[4]{};
        buffers[0].BufferType = SECBUFFER_DATA;
        buffers[0].pvBuffer = pending_.data();
        buffers[0].cbBuffer = static_cast<unsigned long>(pending_.size());
        buffers[1].BufferType = SECBUFFER_EMPTY;
        buffers[2].BufferType = SECBUFFER_EMPTY;
        buffers[3].BufferType = SECBUFFER_EMPTY;
        SecBufferDesc desc{SECBUFFER_VERSION, 4, buffers};

        const SECURITY_STATUS status = ::DecryptMessage(&ctx_, &desc, 0, nullptr);
        if (status == SEC_E_OK || status == SEC_I_RENEGOTIATE) {
          std::vector<char> extra;
          const char* data_ptr = nullptr;
          std::size_t data_size = 0;
          for (int index = 0; index < 4; ++index) {
            if (buffers[index].BufferType == SECBUFFER_DATA && buffers[index].pvBuffer != nullptr) {
              data_ptr = static_cast<const char*>(buffers[index].pvBuffer);
              data_size = buffers[index].cbBuffer;
            } else if (buffers[index].BufferType == SECBUFFER_EXTRA && buffers[index].pvBuffer != nullptr) {
              const char* begin = static_cast<const char*>(buffers[index].pvBuffer);
              extra.assign(begin, begin + buffers[index].cbBuffer);
            }
          }
          plain_.assign(data_ptr == nullptr ? pending_.data() : data_ptr,
                        (data_ptr == nullptr ? pending_.data() : data_ptr) + data_size);
          pending_.swap(extra);
          if (!plain_.empty()) {
            const std::size_t take = std::min<std::size_t>(cap, plain_.size());
            std::memcpy(out, plain_.data(), take);
            plain_.erase(plain_.begin(), plain_.begin() + static_cast<std::ptrdiff_t>(take));
            *got = take;
            return Status::Ok;
          }
          continue;
        }
        if (status == SEC_I_CONTEXT_EXPIRED) {
          return Status::IoError;
        }
        // Windows Schannel 客户端处理不了 TLS 1.3 的 post-handshake NewSessionTicket
        // （Go 服务端默认会发），表现为下面两个错误。信令服务已关闭 session ticket；
        // 这里保留可诊断的错误，而不是静默丢弃记录——丢掉会让后续记录错位。
        if (status == static_cast<SECURITY_STATUS>(0x80090330) ||
            status == static_cast<SECURITY_STATUS>(0x80090317)) {
          std::fprintf(stderr,
                       "tls: 对端发来 TLS 1.3 NewSessionTicket（0x%08lX），Windows Schannel 无法处理；"
                       "请在服务端关闭 session ticket\n",
                       static_cast<unsigned long>(status));
          return Status::IoError;
        }
        if (status != SEC_E_INCOMPLETE_MESSAGE) {
          std::fprintf(stderr, "tls: DecryptMessage 失败 0x%08lX（pending=%zu）\n",
                       static_cast<unsigned long>(status), pending_.size());
          return Status::IoError;
        }
      }
      const ReadOutcome raw_outcome = ReadRaw(tcp_, &pending_, deadline);
      if (raw_outcome == ReadOutcome::Timeout) {
        return Status::Timeout;
      }
      if (raw_outcome != ReadOutcome::Ok) {
        std::fprintf(stderr, "tls: 读取失败（对端关闭或 socket error）\n");
        return Status::IoError;
      }
    }
    return Status::Internal;
  }

  Socket* tcp_{nullptr};  // 非拥有：所有权在 TlsSocket / DialTls
  CredHandle cred_{};
  CtxtHandle ctx_{};
  bool have_cred_{false};
  bool context_started_{false};
  bool handshaken_{false};
  SecPkgContext_StreamSizes sizes_{};
  std::vector<char> pending_;
  std::vector<char> plain_;
  std::string negotiated_version_;
  std::string peer_pin_;
  mutable std::mutex mu_;
  std::uint32_t recv_timeout_ms_{5000};
  std::uint32_t send_timeout_ms_{30000};
};

}  // namespace

Status CreateTlsProvider(TlsProvider** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = new (std::nothrow) SchannelTlsProvider();
  return *out == nullptr ? Status::Internal : Status::Ok;
}

Status DialTls(const Endpoint& endpoint, std::string_view spki_pin_sha256_hex, std::uint32_t timeout_ms,
               Socket** out, std::string* negotiated_version) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (endpoint.host[0] == '\0' || endpoint.port == 0) {
    return Status::InvalidArgument;
  }
  // 先在本地校验 pin 格式：格式错是调用方 bug，不该先建 TCP 再报错。
  std::vector<std::uint8_t> expected_pin;
  if (!ParsePinHex(spki_pin_sha256_hex, &expected_pin)) {
    std::fprintf(stderr, "tls: --tls-pin 必须是 64 位 hex（SPKI SHA-256），收到 %zu 字符\n",
                 spki_pin_sha256_hex.size());
    return Status::InvalidArgument;
  }
  (void)expected_pin;  // 只做格式校验；实际比较在 provider 的握手内部完成
  const std::uint32_t total_ms = timeout_ms == 0 ? 5000u : timeout_ms;

  Socket* raw_tcp = nullptr;
  const Status dial_status = Dial(endpoint, total_ms, &raw_tcp);
  if (!IsOk(dial_status) || raw_tcp == nullptr) {
    std::fprintf(stderr, "tls: 连接 %s:%u 失败\n", endpoint.host, static_cast<unsigned>(endpoint.port));
    return IsOk(dial_status) ? Status::IoError : dial_status;
  }
  std::unique_ptr<Socket> tcp(raw_tcp);

  TlsProvider* raw_provider = nullptr;
  const Status provider_status = CreateTlsProvider(&raw_provider);
  if (!IsOk(provider_status) || raw_provider == nullptr) {
    tcp->Close();
    return Status::Internal;
  }
  std::unique_ptr<TlsProvider> provider(raw_provider);

  auto tls = std::make_unique<TlsSocket>(std::move(tcp), std::move(provider));
  const Status handshake_status = tls->Handshake(endpoint.host, spki_pin_sha256_hex, total_ms);
  if (!IsOk(handshake_status)) {
    tls->Close();
    return handshake_status;
  }
  (void)tls->SetTimeout(5000, 30000);
  if (negotiated_version != nullptr) {
    *negotiated_version = std::string(tls->negotiated_version());
  }
  *out = tls.release();
  return Status::Ok;
}

}  // namespace transport
}  // namespace nycdesk
