// TLS 客户端传输实现（Windows Schannel/SSPI）：1.3 优先，旧 Schannel 回退 1.2-legacy。
//
// 只实现 transport/tls.hpp 的一个符号：把 TCP 上的 TLS 记录层变成与 WinSocket
// 同语义的 Socket（Send 全量/Recv 可能 1 字节/Timeout 是正常空轮询）。
//
// 与 tests/spike/tls_lib/schannel_client_tls13.cpp 的关系：本文件是它的产品化版本，
// 但**不接受**"跳过证书校验"：spike 用 SCH_CRED_MANUAL_CRED_VALIDATION 只是为了跑通，
// 这里保留 MANUAL_CRED_VALIDATION 以支持自签开发证书，同时**必须**在握手后自己做
// SPKI SHA-256 pin 校验（没有 pin 就拒绝连接）。这样自签场景不必关校验，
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

#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS  // 见 spike：开关打开后 SCH_CREDENTIALS/TLS_PARAMETERS 才可见

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
// SCHANNEL_USE_BLACKLISTS 要求 UNICODE_STRING 先可见，所以 winternl.h 必须在 schannel.h 之前。
#include <winternl.h>

#include <schannel.h>
#include <security.h>
#include <sspi.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/transport/tls.hpp"

namespace nycdesk {
namespace transport {
namespace {

constexpr DWORD kDisabledProtocols =
    static_cast<DWORD>(SP_PROT_PCT1 | SP_PROT_SSL2 | SP_PROT_SSL3 | SP_PROT_TLS1_0 | SP_PROT_TLS1_1 |
                       SP_PROT_TLS1_2 | SP_PROT_DTLS1_0 | SP_PROT_DTLS1_2);

Status EnsureWinsock() {
  static std::once_flag once;
  static Status result = Status::Internal;
  std::call_once(once, [] {
    WSADATA data{};
    result = (WSAStartup(MAKEWORD(2, 2), &data) == 0) ? Status::Ok : Status::IoError;
  });
  return result;
}

using Deadline = std::chrono::steady_clock::time_point;

Deadline MakeDeadline(std::uint32_t timeout_ms) {
  return std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
}

std::uint32_t RemainingMs(Deadline deadline) {
  const auto now = std::chrono::steady_clock::now();
  if (now >= deadline) {
    return 0;
  }
  const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
  return remaining.count() == 0 ? 1u : static_cast<std::uint32_t>(remaining.count());
}

enum class ReadOutcome { Ok, Timeout, Eof, Error };

int WaitReadable(SOCKET handle, std::uint32_t timeout_ms) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(handle, &set);
  timeval timeout{};
  timeout.tv_sec = static_cast<long>(timeout_ms / 1000u);
  timeout.tv_usec = static_cast<long>((timeout_ms % 1000u) * 1000u);
  return ::select(0, &set, nullptr, nullptr, &timeout);
}

bool WaitWritable(SOCKET handle, std::uint32_t timeout_ms) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(handle, &set);
  timeval timeout{};
  timeout.tv_sec = static_cast<long>(timeout_ms / 1000u);
  timeout.tv_usec = static_cast<long>((timeout_ms % 1000u) * 1000u);
  return ::select(0, nullptr, &set, nullptr, &timeout) > 0;
}

ReadOutcome ReadExact(SOCKET handle, char* dest, std::size_t need, Deadline deadline) {
  std::size_t got = 0;
  while (got < need) {
    const std::uint32_t remaining_ms = RemainingMs(deadline);
    if (remaining_ms == 0) {
      return ReadOutcome::Timeout;
    }
    const int ready = WaitReadable(handle, remaining_ms);
    if (ready == 0) {
      return ReadOutcome::Timeout;
    }
    if (ready < 0) {
      return ReadOutcome::Error;
    }
    const int chunk = ::recv(handle, dest + got, static_cast<int>(need - got), 0);
    if (chunk == 0) {
      return ReadOutcome::Eof;  // 对端有序关闭，且记录没读完
    }
    if (chunk < 0) {
      return ReadOutcome::Error;
    }
    got += static_cast<std::size_t>(chunk);
  }
  return ReadOutcome::Ok;
}

// 握手期间必须**一次只读一条完整的 TLS 记录**。
// 原因：InitializeSecurityContext 成功时不会告诉我们它消费了多少字节；如果一次
// recv 把 Finished 与紧随其后的 post-handshake NewSessionTicket（Go 服务端默认会发）
// 读进同一个缓冲区，那么"清空/保留"两种做法都会破坏记录边界 ——
// 保留会把已消费的字节再喂给 DecryptMessage（SEC_E_DECRYPT_FAILURE），
// 清空则可能丢掉一条记录的前半截。按 5 字节记录头 + 声明长度精确读取即可绕开。
ReadOutcome ReadRecord(SOCKET handle, std::vector<char>* pending, Deadline deadline) {
  char header[5] = {0};
  const ReadOutcome header_outcome = ReadExact(handle, header, sizeof(header), deadline);
  if (header_outcome != ReadOutcome::Ok) {
    return header_outcome;
  }
  const std::size_t payload =
      (static_cast<std::size_t>(static_cast<unsigned char>(header[3])) << 8) |
      static_cast<std::size_t>(static_cast<unsigned char>(header[4]));
  std::vector<char> record(5 + payload);
  std::memcpy(record.data(), header, sizeof(header));
  if (payload != 0) {
    const ReadOutcome body_outcome = ReadExact(handle, record.data() + 5, payload, deadline);
    if (body_outcome != ReadOutcome::Ok) {
      return body_outcome;
    }
  }
  pending->swap(record);
  return ReadOutcome::Ok;
}

bool SendAll(SOCKET handle, const char* data, std::size_t size, Deadline deadline) {
  std::size_t sent = 0;
  while (sent < size) {
    const int chunk = ::send(handle, data + sent, static_cast<int>(size - sent), 0);
    if (chunk > 0) {
      sent += static_cast<std::size_t>(chunk);
      continue;
    }
    if (chunk < 0 && WSAGetLastError() == WSAEWOULDBLOCK) {
      const std::uint32_t remaining_ms = RemainingMs(deadline);
      if (remaining_ms == 0 || !WaitWritable(handle, remaining_ms)) {
        return false;
      }
      continue;
    }
    return false;
  }
  return true;
}

ReadOutcome ReadRaw(SOCKET handle, std::vector<char>* buffer, Deadline deadline) {
  const std::uint32_t remaining_ms = RemainingMs(deadline);
  if (remaining_ms == 0) {
    return ReadOutcome::Timeout;
  }
  const int ready = WaitReadable(handle, remaining_ms);
  if (ready == 0) {
    return ReadOutcome::Timeout;
  }
  if (ready < 0) {
    return ReadOutcome::Error;
  }
  char chunk[16384];
  const int got = ::recv(handle, chunk, static_cast<int>(sizeof(chunk)), 0);
  if (got == 0) {
    return ReadOutcome::Eof;
  }
  if (got < 0) {
    return ReadOutcome::Error;
  }
  buffer->insert(buffer->end(), chunk, chunk + got);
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

class SchannelSocket final : public Socket {
 public:
  SchannelSocket(SOCKET handle, CredHandle cred, CtxtHandle ctx, SecPkgContext_StreamSizes sizes,
                 std::vector<char> pending)
      : handle_(handle), cred_(cred), ctx_(ctx), sizes_(sizes), pending_(std::move(pending)) {}

  ~SchannelSocket() override { Close(); }

  Status Send(ByteSpan data) override {
    std::lock_guard<std::mutex> guard(mu_);
    if (handle_ == INVALID_SOCKET) {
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

  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    if (out == nullptr || got == nullptr) {
      return Status::InvalidArgument;
    }
    *got = 0;
    std::lock_guard<std::mutex> guard(mu_);
    if (handle_ == INVALID_SOCKET) {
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

  void Close() override {
    std::lock_guard<std::mutex> guard(mu_);
    if (context_started_) {
      (void)::DeleteSecurityContext(&ctx_);
      context_started_ = false;
    }
    if (have_cred_) {
      (void)::FreeCredentialsHandle(&cred_);
      have_cred_ = false;
    }
    if (handle_ != INVALID_SOCKET) {
      ::closesocket(handle_);
      handle_ = INVALID_SOCKET;
    }
  }

 private:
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
    return SendAll(handle_, buffer.data(), total, MakeDeadline(send_timeout_ms_));
  }

  Status DecryptLocked(void* out, std::size_t cap, std::size_t* got) {
    const Deadline deadline = MakeDeadline(recv_timeout_ms_);
    for (int attempt = 0; attempt < 64; ++attempt) {
      if (pending_.empty()) {
        const ReadOutcome outcome = ReadRecord(handle_, &pending_, deadline);
        if (outcome == ReadOutcome::Timeout) {
          std::fprintf(stderr, "tls: 等待记录超时\n");
          return Status::Timeout;
        }
        if (outcome == ReadOutcome::Eof) {
          std::fprintf(stderr, "tls: 对端关闭连接（记录未读完整）\n");
          return Status::IoError;
        }
        if (outcome != ReadOutcome::Ok) {
          std::fprintf(stderr, "tls: 读记录失败（socket error）\n");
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
      const ReadOutcome raw_outcome = ReadRaw(handle_, &pending_, deadline);
      if (raw_outcome == ReadOutcome::Timeout) {
        return Status::Timeout;
      }
      if (raw_outcome == ReadOutcome::Eof) {
        std::fprintf(stderr, "tls: 对端关闭连接\n");
        return Status::IoError;
      }
      if (raw_outcome != ReadOutcome::Ok) {
        std::fprintf(stderr, "tls: 读取失败（socket error）\n");
        return Status::IoError;
      }
    }
    return Status::Internal;
  }
  SOCKET handle_{INVALID_SOCKET};
  CredHandle cred_{};
  CtxtHandle ctx_{};
  bool have_cred_{true};
  bool context_started_{true};
  SecPkgContext_StreamSizes sizes_{};
  std::vector<char> pending_;
  std::vector<char> plain_;
  std::mutex mu_;
  std::uint32_t recv_timeout_ms_{5000};
  std::uint32_t send_timeout_ms_{30000};
};

// 握手循环。错误按 Timeout / IoError 区分，由调用方给出不同诊断。
Status Handshake(SOCKET handle, CredHandle* cred, CtxtHandle* ctx, std::vector<char>* pending,
                 const wchar_t* target_name, Deadline deadline) {
  const DWORD request_flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
                              ISC_REQ_EXTENDED_ERROR | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM |
                              ISC_REQ_MANUAL_CRED_VALIDATION;
  bool first_call = true;
  for (int iteration = 0; iteration < 64; ++iteration) {
    if (!first_call && pending->empty()) {
      const ReadOutcome outcome = ReadRecord(handle, pending, deadline);
      if (outcome == ReadOutcome::Timeout) {
        std::fprintf(stderr, "tls: 握手读记录超时\n");
        return Status::Timeout;
      }
      if (outcome != ReadOutcome::Ok) {
        std::fprintf(stderr, outcome == ReadOutcome::Eof ? "tls: 握手中对端关闭连接\n"
                                                        : "tls: 握手读记录失败（socket error）\n");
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
      const bool sent = SendAll(handle, static_cast<const char*>(out_buffer.pvBuffer), out_buffer.cbBuffer, deadline);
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
      const ReadOutcome outcome = ReadRecord(handle, &more, deadline);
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

SOCKET ConnectTcp(const Endpoint& endpoint, Deadline deadline) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  addrinfo* found = nullptr;
  char service[8] = {0};
  std::snprintf(service, sizeof(service), "%u", static_cast<unsigned>(endpoint.port));
  if (::getaddrinfo(endpoint.host, service, &hints, &found) != 0 || found == nullptr) {
    return INVALID_SOCKET;
  }
  SOCKET handle = INVALID_SOCKET;
  for (addrinfo* cursor = found; cursor != nullptr && handle == INVALID_SOCKET; cursor = cursor->ai_next) {
    SOCKET candidate = ::socket(cursor->ai_family, cursor->ai_socktype, cursor->ai_protocol);
    if (candidate == INVALID_SOCKET) {
      continue;
    }
    u_long nonblocking = 1;
    ::ioctlsocket(candidate, FIONBIO, &nonblocking);
    const int rc = ::connect(candidate, cursor->ai_addr, static_cast<int>(cursor->ai_addrlen));
    if (rc != 0) {
      const int code = WSAGetLastError();
      if (code != WSAEWOULDBLOCK || RemainingMs(deadline) == 0 ||
          !WaitWritable(candidate, RemainingMs(deadline))) {
        ::closesocket(candidate);
        continue;
      }
      int error = 0;
      int length = static_cast<int>(sizeof(error));
      if (::getsockopt(candidate, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 ||
          error != 0) {
        ::closesocket(candidate);
        continue;
      }
    }
    u_long blocking = 0;
    ::ioctlsocket(candidate, FIONBIO, &blocking);
    int nodelay = 1;
    (void)::setsockopt(candidate, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay),
                       sizeof(nodelay));
    handle = candidate;
  }
  ::freeaddrinfo(found);
  return handle;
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

}  // namespace

Status DialTls(const Endpoint& endpoint, std::string_view spki_pin_sha256_hex, std::uint32_t timeout_ms,
               Socket** out, std::string* negotiated_version) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (endpoint.host[0] == '\0' || endpoint.port == 0) {
    return Status::InvalidArgument;
  }
  std::vector<std::uint8_t> expected_pin;
  if (!ParsePinHex(spki_pin_sha256_hex, &expected_pin)) {
    std::fprintf(stderr, "tls: --tls-pin 必须是 64 位 hex（SPKI SHA-256），收到 %zu 字符\n",
                 spki_pin_sha256_hex.size());
    return Status::InvalidArgument;
  }
  if (!IsOk(EnsureWinsock())) {
    return Status::IoError;
  }
  const std::uint32_t total_ms = timeout_ms == 0 ? 5000u : timeout_ms;
  const Deadline deadline = MakeDeadline(total_ms);
  const SOCKET handle = ConnectTcp(endpoint, deadline);
  if (handle == INVALID_SOCKET) {
    std::fprintf(stderr, "tls: 连接 %s:%u 失败\n", endpoint.host, static_cast<unsigned>(endpoint.port));
    return Status::IoError;
  }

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
    ::closesocket(handle);
    return Status::IoError;
  }

  const char* const mode = legacy_tls12 ? "1.2-legacy" : "1.3";
  CtxtHandle ctx{};
  auto abort_connection = [&](const char* reason, Status failure = Status::IoError) -> Status {
    if (reason != nullptr) {
      std::fprintf(stderr, "tls: %s（mode=%s）\n", reason, mode);
    }
    (void)::DeleteSecurityContext(&ctx);
    (void)::FreeCredentialsHandle(&cred);
    ::closesocket(handle);
    return failure;
  };

  std::vector<char> pending;
  wchar_t target_name[128] = {0};
  if (::MultiByteToWideChar(CP_UTF8, 0, endpoint.host, -1, target_name,
                            static_cast<int>(sizeof(target_name) / sizeof(target_name[0]))) <= 0) {
    target_name[0] = L'\0';
  }
  const Status handshake_status = Handshake(handle, &cred, &ctx, &pending, target_name, deadline);
  if (!IsOk(handshake_status)) {
    return abort_connection(handshake_status == Status::Timeout ? "握手超时" : "握手失败",
                            handshake_status);
  }

  // 版本落点 2：协商结果复核。1.3 路径拒绝任何降级；1.2-legacy 路径只接受 1.2。
  // 配置被误读、或对端改走别的版本时，这里是唯一能阻止连接继续的地方。
  const DWORD expected_protocol = legacy_tls12 ? SP_PROT_TLS1_2_CLIENT : SP_PROT_TLS1_3_CLIENT;
  SecPkgContext_ConnectionInfo info{};
  if (::QueryContextAttributesW(&ctx, SECPKG_ATTR_CONNECTION_INFO, &info) != SEC_E_OK ||
      info.dwProtocol != expected_protocol) {
    std::fprintf(stderr, "tls: 协商版本 0x%08lX 与预期（%s）不符，拒绝\n",
                 static_cast<unsigned long>(info.dwProtocol), legacy_tls12 ? "TLS 1.2" : "TLS 1.3");
    return abort_connection(nullptr);
  }

  // 身份：两条路径共用同一套 SPKI pin 校验（证书认证不因版本回退而放松）。
  PCCERT_CONTEXT peer = nullptr;
  if (::QueryContextAttributesW(&ctx, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &peer) != SEC_E_OK || peer == nullptr) {
    return abort_connection("取不到对端证书");
  }
  std::vector<std::uint8_t> actual_pin;
  const bool hashed = SpkiSha256(peer, &actual_pin);
  (void)::CertFreeCertificateContext(peer);
  if (!hashed || !crypto::ConstantTimeEqual(MakeSpan(actual_pin.data(), actual_pin.size()),
                                            MakeSpan(expected_pin.data(), expected_pin.size()))) {
    return abort_connection("SPKI pin 不匹配（TLS_PIN_MISMATCH）");
  }

  SecPkgContext_StreamSizes sizes{};
  if (::QueryContextAttributesW(&ctx, SECPKG_ATTR_STREAM_SIZES, &sizes) != SEC_E_OK) {
    return abort_connection("取不到流参数");
  }

  if (negotiated_version != nullptr) {
    *negotiated_version = mode;
  }
  *out = new SchannelSocket(handle, cred, ctx, sizes, std::move(pending));
  return Status::Ok;
}

}  // namespace transport
}  // namespace nycdesk
