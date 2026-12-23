// Schannel 记录层的**共用实现**（平台私有头，不进 include/）。
//
// 客户端与服务器的差别只在握手：InitializeSecurityContext vs AcceptSecurityContext、
// 凭据方向 OUTBOUND vs INBOUND。握手之后的记录层（分片读、EXTRA 缓冲、deadline、
// EncryptMessage/DecryptMessage、协商版本与对端 SPKI pin 的取值）逐字节相同。
// 这条边界是有教训的：记录头/记录体的读取必须"一次一条完整记录"，两处各写一份，
// 迟早有一份会在某次改动里丢掉 SECBUFFER_EXTRA 或 reset deadline（见 tls_loopback 用例）。
//
// 本头只允许被 win_media 下的 TLS 实现包含：它需要 <schannel.h>/<sspi.h>。

#ifndef NYCDESK_WIN_MEDIA_TLS_SCHANNEL_STREAM_HPP_
#define NYCDESK_WIN_MEDIA_TLS_SCHANNEL_STREAM_HPP_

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
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace nycdesk {
namespace transport {
namespace tls_detail {

constexpr DWORD kDisabledProtocols =
    static_cast<DWORD>(SP_PROT_PCT1 | SP_PROT_SSL2 | SP_PROT_SSL3 | SP_PROT_TLS1_0 | SP_PROT_TLS1_1 |
                       SP_PROT_TLS1_2 | SP_PROT_DTLS1_0 | SP_PROT_DTLS1_2);

enum class ReadOutcome { Ok, Timeout, Error };

// 精确读满 need 字节。超时与链路错误必须区分：前者是正常的空轮询/预算用尽，
// 后者意味着必须断开（诊断文本也不同）。
inline ReadOutcome ReadExact(Socket* tcp, char* dest, std::size_t need, Deadline deadline) {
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
// 原因：InitializeSecurityContext/AcceptSecurityContext 成功时不会告诉我们它消费了多少
// 字节；如果一次 recv 把 Finished 与紧随其后的 post-handshake NewSessionTicket（Go 服务端
// 默认会发）读进同一个缓冲区，那么"清空/保留"两种做法都会破坏记录边界 ——
// 保留会把已消费的字节再喂给 DecryptMessage（SEC_E_DECRYPT_FAILURE），
// 清空则可能丢掉一条记录的前半截。按 5 字节记录头 + 声明长度精确读取即可绕开。
inline ReadOutcome ReadRecord(Socket* tcp, std::vector<char>* pending, Deadline deadline) {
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
// 只用于**握手**：握手有 Deadline 兜底，而且发生在会话循环之前，阻塞在这里不会堵住任何一拍的读。
// 会话热循环一律走 WriteSome（见 SchannelStream::WriteSome 的注释）。
inline bool SendAll(Socket* tcp, const char* data, std::size_t size, Deadline deadline) {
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
inline ReadOutcome ReadRaw(Socket* tcp, std::vector<char>* buffer, Deadline deadline) {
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

// 一次非阻塞探测读：不看 deadline，只问 socket"现在有没有字节"。
// 与 ReadRaw 的区别：poll 模式下 deadline 就是 0（Channel 的语义），若沿用 ReadRaw
// 会在 RemainingMs()==0 处直接返回 Timeout —— 数据明明到了也读不到（实测踩过）。
inline ReadOutcome ReadSome(Socket* tcp, std::vector<char>* buffer) {
  // 必须先把 socket 的 recv 预算打回 0：握手阶段的 ReadExact 会把它留成正数，
  // 否则这次"探测"会阻塞到对端关闭 —— Channel 随即判定链路死亡并清空接收队列，
  // 已经解出来的消息就跟着丢了（实测：数据到了、宿主却一个都没处理）。
  (void)tcp->SetTimeout(0, 0);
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
inline bool ParsePinHex(std::string_view text, std::vector<std::uint8_t>* out) {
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

inline std::string HexFromBytes(const std::vector<std::uint8_t>& bytes) {
  static const char kHex[] = "0123456789abcdef";
  std::string text;
  text.reserve(bytes.size() * 2);
  for (const std::uint8_t value : bytes) {
    text.push_back(kHex[value >> 4]);
    text.push_back(kHex[value & 0x0F]);
  }
  return text;
}

// 叶子证书的 SubjectPublicKeyInfo DER 做 SHA-256（与 Go secure.FingerprintSPKI 同口径）。
inline bool SpkiSha256(PCCERT_CONTEXT cert, std::vector<std::uint8_t>* digest) {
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
  der.resize(size);
  const crypto::Sha256Digest hashed = crypto::Sha256(MakeSpan(der.data(), der.size()));
  digest->assign(hashed.begin(), hashed.end());
  return true;
}

// 协商版本 → 日志口径。1.3 与 1.2-legacy 之外的一切（含 0）都不返回名字，
// 调用方据此拒绝继续（版本落点 2）。
inline std::string_view ProtocolName(DWORD protocol) {
  if (protocol == SP_PROT_TLS1_3_CLIENT || protocol == SP_PROT_TLS1_3_SERVER) {
    return "1.3";
  }
  if (protocol == SP_PROT_TLS1_2_CLIENT || protocol == SP_PROT_TLS1_2_SERVER) {
    return "1.2-legacy";
  }
  return {};
}

// 握手完成后的一切：Write/Read/SetTimeout/Close + 协商版本 + 对端 pin。
// 两个 provider 都继承它，只负责自己的握手循环。
class SchannelStream : public TlsStream {
 public:
  ~SchannelStream() override { Close(); }

  // 全量写或错误（握手、信令这类"要么整条发出去、要么算失败"的调用方用它）。
  // 实现就是"反复 WriteSome 直到写完"，因此两条路径的记录顺序一定一致：
  // 谁都不能越过 out_pending_ 里没写完的那半条记录。
  Status Write(ByteSpan data) override {
    std::lock_guard<std::mutex> guard(mu_);
    if (!handshaken_ || tcp_ == nullptr) {
      return Status::IoError;
    }
    const Deadline deadline = Deadline::AfterMillis(send_timeout_ms_);
    std::size_t offset = 0;
    while (offset < data.size) {
      std::size_t chunk = 0;
      const Status status = WriteSomeLocked(
          MakeSpan(data.data + offset, data.size - offset), &chunk);
      if (!IsOk(status)) {
        return status;
      }
      offset += chunk;
      if (chunk > 0) {
        continue;
      }
      // 内核满了：阻塞调用的语义就是"等对端把窗口让出来"，预算由 deadline 卡住。
      if (deadline.expired()) {
        return Status::Timeout;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return Status::Ok;
  }

  Status WriteSome(ByteSpan data, std::size_t* written) override {
    if (written == nullptr) {
      return Status::InvalidArgument;
    }
    std::lock_guard<std::mutex> guard(mu_);
    return WriteSomeLocked(data, written);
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

  // 以下成员与内部状态**故意是 public**：本头是 win_media 私有的实现细节（不在 include/ 下、
  // 不对外安装），被客户端与服务端两个同级 .cpp 共享。改用 protected/派生会把两个常见的
  // 公共基类拼成菱形继承（TlsProvider 与 SchannelStream 都继承 TlsStream），
  // 那点封装换来的是 static_cast/dynamic_cast 与 virtual 基类的负担，不划算。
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
    // 没写出去的那半条记录也一起丢掉：清空之后这条流就是"没有未完成的事"，
    // 下一次写从干净状态开始（Close/重连时要的正是这个）。
    out_pending_.clear();
    handshaken_ = false;
  }

  // 握手成功后由各自的 provider 调用：取流参数并落版本/pin（版本复核在调用方）。
  Status FinishHandshakeLocked(std::string_view version, const std::vector<std::uint8_t>& peer_pin) {
    SecPkgContext_StreamSizes sizes{};
    if (::QueryContextAttributesW(&ctx_, SECPKG_ATTR_STREAM_SIZES, &sizes) != SEC_E_OK) {
      std::fprintf(stderr, "tls: 取不到流参数\n");
      CleanupLocked();
      return Status::IoError;
    }
    sizes_ = sizes;
    negotiated_version_.assign(version);
    peer_pin_ = HexFromBytes(peer_pin);
    handshaken_ = true;
    return Status::Ok;
  }

  // 加密一条记录（载荷 ≤ cbMaximumMessage）到 out_pending_。它**不写 socket**：
  // 写由 FlushPendingLocked 一次做完，这样"加密完成但没写出去"的那条记录有确定的家，
  // 下一拍接着写它，不会重新加密（重新加密＝重发，对端会看到重复字节）。
  bool EncryptLocked(const std::uint8_t* data, std::size_t size) {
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
    out_pending_.assign(buffer.data(), buffer.data() + total);
    return true;
  }

  // 把 out_pending_ 里那条记录尽量写出去（一次非阻塞写）。Ok = 没出错，可能还剩一截。
  Status FlushPendingLocked() {
    if (out_pending_.empty()) {
      return Status::Ok;
    }
    std::size_t sent = 0;
    const Status status = tcp_->SendSome(
        MakeSpan(reinterpret_cast<const std::uint8_t*>(out_pending_.data()), out_pending_.size()),
        &sent);
    // Socket::SendSome 的契约：*sent 的字节已经交给本层，无论返回 Ok 还是 Busy 都不许再发。
    // 以前把 Busy 当错误直接返回、且不消费 sent，下一拍会把已经发出去的半条记录重发一遍，
    // 对端 TLS 记录 MAC 直接失败（NYCD-331）。
    if (sent >= out_pending_.size()) {
      out_pending_.clear();
    } else if (sent > 0) {
      out_pending_.erase(out_pending_.begin(),
                         out_pending_.begin() + static_cast<std::ptrdiff_t>(sent));
    }
    if (status == Status::Busy) {
      return Status::Ok;
    }
    return IsOk(status) ? Status::Ok : status;
  }

  // 写一部分明文字节。每拍最多把内核能吞的那些记录写出去，遇到第一条写不完的记录就停 ——
  // 剩下的明文字节**不再从调用方取**（*written 停在已经加密完的那条记录边界上）。
  Status WriteSomeLocked(ByteSpan data, std::size_t* written) {
    *written = 0;
    if (!handshaken_ || tcp_ == nullptr) {
      return Status::IoError;
    }
    for (;;) {
      // 上一拍没写完的那条记录优先：记录顺序就是字节顺序，新记录只能排在它后面。
      const Status flushed = FlushPendingLocked();
      if (!IsOk(flushed)) {
        return flushed;
      }
      if (!out_pending_.empty()) {
        return Status::Ok;   // 内核还是满的；*written 停在已加密的记录边界上
      }
      if (*written >= data.size) {
        return Status::Ok;
      }
      const std::size_t chunk =
          std::min<std::size_t>(data.size - *written, sizes_.cbMaximumMessage);
      if (!EncryptLocked(data.data + *written, chunk)) {
        return Status::IoError;
      }
      *written += chunk;
    }
  }

  Status DecryptLocked(void* out, std::size_t cap, std::size_t* got) {
    // recv 预算 0 = **非阻塞轮询**，与 net.hpp 的 Socket 同语义：`SetTimeout(0, …)` 之后
    // 一次 Recv 没数据就返回 Timeout。Channel 正是这样用的（channel.cpp:52/227）。
    // 若把 0 当成"deadline 已过期"，DecryptMessage 就永远拿不到一个字节。
    const bool poll_only = recv_timeout_ms_ == 0;
    const Deadline deadline = Deadline::AfterMillis(recv_timeout_ms_);
    for (int attempt = 0; attempt < 64; ++attempt) {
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
          // 先拷贝再交换：data_ptr 指向 pending_ 的缓冲区，swap 之后就失效了。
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
          continue;  // 这条记录没有应用数据（如握手/告警），接着解下一条
        }
        if (status == SEC_I_CONTEXT_EXPIRED) {
          return Status::IoError;
        }
        // Windows Schannel 客户端处理不了 TLS 1.3 的 post-handshake NewSessionTicket
        // （Go 服务端默认会发），表现为下面两个错误。会话通道的服务端身份用
        // SCH_CRED_DISABLE_RECONNECTS 达到同样效果。这里保留可诊断的错误，
        // 而不是静默丢弃记录——丢掉会让后续记录错位。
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
        // SEC_E_INCOMPLETE_MESSAGE：这条记录还没收全，往下补读。**不能**在这里直接返回
        // Timeout —— 大消息（一帧视频跨十几条记录、TCP 又按 4KB 切）会让缓冲区永远缺
        // 最后一截，表现为"对端一直在发、本端一帧都收不到"（实测踩过）。
      }
      if (poll_only) {
        // 非阻塞：只探一次"有没有字节"。半条记录留在 pending_，下一拍接着读。
        const ReadOutcome raw = ReadSome(tcp_, &pending_);
        if (raw == ReadOutcome::Timeout) {
          return Status::Timeout;
        }
        if (raw != ReadOutcome::Ok) {
          std::fprintf(stderr, "tls: 读取失败（对端关闭或 socket error）\n");
          return Status::IoError;
        }
        if (pending_.empty()) {
          return Status::Timeout;
        }
        continue;
      }
      const ReadOutcome outcome = ReadRecord(tcp_, &pending_, deadline);
      if (outcome == ReadOutcome::Timeout) {
        // 空轮询是**正常**语义（契约：超时返回 Timeout），会话层每拍都会来一次；
        // 这里不能打日志，否则一条空闲会话就能刷满 stdout（实测 4 万行/6 秒）。
        return Status::Timeout;
      }
      if (outcome != ReadOutcome::Ok) {
        std::fprintf(stderr, "tls: 读记录失败（对端关闭或 socket error）\n");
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
  std::vector<char> pending_;      // 入站：还没解完的记录
  std::vector<char> plain_;        // 入站：已解出、还没交给调用方的明文
  std::vector<char> out_pending_;  // 出站：已加密、还没写完的那条记录（≤1 条，有界）
  std::string negotiated_version_;
  std::string peer_pin_;
  mutable std::mutex mu_;
  std::uint32_t recv_timeout_ms_{5000};
  std::uint32_t send_timeout_ms_{30000};
};

}  // namespace tls_detail
}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_WIN_MEDIA_TLS_SCHANNEL_STREAM_HPP_
