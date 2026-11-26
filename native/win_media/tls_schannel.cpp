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

#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "tls_schannel_stream.hpp"

namespace nycdesk {
namespace transport {
namespace {

using tls_detail::ParsePinHex;
using tls_detail::ProtocolName;
using tls_detail::SchannelStream;
using tls_detail::SpkiSha256;
using tls_detail::ReadRecord;
using tls_detail::ReadOutcome;
using tls_detail::SendAll;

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
  ~SchannelTlsProvider() override { Close(); }

  Status Handshake(Socket* tcp, const char* target_name, std::string_view expected_spki_pin_sha256_hex,
                   std::uint32_t timeout_ms) override {
    if (tcp == nullptr || target_name == nullptr) {
      return Status::InvalidArgument;
    }
    std::lock_guard<std::mutex> guard(stream_->mu_);
    if (stream_->handshaken_) {
      return Status::InvalidArgument;  // 只允许握手一次，避免复用安全上下文
    }
    std::vector<std::uint8_t> expected_pin;
    if (!ParsePinHex(expected_spki_pin_sha256_hex, &expected_pin)) {
      std::fprintf(stderr, "tls: pin 必须是 64 位 hex（SPKI SHA-256），收到 %zu 字符\n",
                   expected_spki_pin_sha256_hex.size());
      return Status::InvalidArgument;
    }
    stream_->tcp_ = tcp;
    const std::uint32_t total_ms = timeout_ms == 0 ? 5000u : timeout_ms;
    const Deadline deadline = Deadline::AfterMillis(total_ms);

    // 版本落点 1：先要 1.3-only 凭据；仅当本机 Schannel 无 1.3 时回退 1.2-legacy（D-026）。
    bool legacy_tls12 = false;
    SECURITY_STATUS status = AcquireModernCredential(&stream_->cred_);
    if (status == SEC_E_ALGORITHM_MISMATCH || status == SEC_E_NO_CREDENTIALS) {
      std::fprintf(stderr,
                   "tls: 本机 Schannel 无 TLS 1.3（0x%08lX，Win10 1903 之前 / Server 2019）；"
                   "回退 TLS 1.2 强加密，仍强制 SPKI pin\n",
                   static_cast<unsigned long>(status));
      legacy_tls12 = true;
      status = AcquireLegacyCredential(&stream_->cred_);
    }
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
    std::vector<std::uint8_t> actual_pin;
    const bool hashed = SpkiSha256(peer, &actual_pin);
    (void)::CertFreeCertificateContext(peer);
    if (!hashed || !crypto::ConstantTimeEqual(MakeSpan(actual_pin.data(), actual_pin.size()),
                                              MakeSpan(expected_pin.data(), expected_pin.size()))) {
      std::fprintf(stderr, "tls: SPKI pin 不匹配（TLS_PIN_MISMATCH）\n");
      stream_->CleanupLocked();
      // 单独的状态码：上层要能把它与"网络断了"分开，否则 UI 只能报"连不上"。
      return Status::PinMismatch;
    }
    return stream_->FinishHandshakeLocked(mode, actual_pin);
  }

  Status Write(ByteSpan data) override { return stream_->Write(data); }
  Status Read(void* out, std::size_t cap, std::size_t* got) override { return stream_->Read(out, cap, got); }
  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    return stream_->SetTimeout(recv_ms, send_ms);
  }
  std::string_view NegotiatedVersion() const override { return stream_->NegotiatedVersion(); }
  std::string_view PeerPin() const override { return stream_->PeerPin(); }
  void Close() override { stream_->Close(); }

 private:
  // 流状态放在共用基类里；这里用 unique_ptr 是为了析构顺序明确（先释放安全上下文）。
  std::unique_ptr<SchannelStream> stream_{std::make_unique<SchannelStream>()};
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
