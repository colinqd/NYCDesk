// TLS 传输的 Linux 实现（OpenSSL 3.x）：客户端 provider + 服务端 provider + 服务端身份。
//
// 为什么 Linux 侧一直缺这一块：Schannel 的实现（native/win_media/tls_schannel*.cpp）用的是
// Windows 的 SSPI 凭据模型，Linux 没有对应物；没有它，`nycdesk_host` 只能在明文下跑，
// 「身份/TLS 与 Windows 同口径」就不成立（docs 与 README 都把这条记成阻塞项）。
//
// 三条与 Windows 侧**必须逐条对齐**的纪律：
//   1. **pin 校验在握手内部**：客户端在 SSL_connect 成功之后、把流交给调用方之前比对
//      SPKI SHA-256；不符返回 PinMismatch，流一律不外泄。服务端在 SSL_accept 之后、
//      交出流之前做同一件事（双向认证时）。
//   2. **只许 TLS 1.3**：min/max proto 都钉在 TLS1_3_VERSION。1.2-legacy 的降级只在
//      Schannel 没有 1.3 的机器上存在，OpenSSL 3.x 没有这个借口。
//   3. **钉的对象有两种口径**（D-053）：信令钉签发 CA（链里除叶子之外的任意一张），
//      会话钉叶子。链里只有叶子却要求钉 CA → ChainIncomplete，**绝不**退化成钉叶子。
//
// 记录层为什么走内存 BIO：本仓库的 Socket 抽象只给 Send/Recv/SetTimeout，没有 fd，
// 所以不能 select()。SSL 挂一对内存 BIO，握手/读写时把 wbio 里的字节 Send 出去、
// 把 Recv 到的字节 BIO_write 进 rbio —— 超时语义因此完全由 Socket::SetTimeout 决定，
// 与 Schannel 那条路径（ReadExact/ReadRecord + Deadline）是同一套语义。

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/pkcs12.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/hex.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/tls.hpp"
#include "nycdesk/transport/tls_provider.hpp"

#include "openssl_internal.hpp"

namespace nycdesk {
namespace transport {
namespace {

// 证书 SPKI 的 SHA-256（小写 hex）。与 Windows 侧 tls_detail::SpkiSha256 同一口径：
// 哈希的是 DER 编码的 SubjectPublicKeyInfo，不是整张证书。
bool SpkiPinOfCert(X509* cert, std::string* out) {
  if (cert == nullptr || out == nullptr) {
    return false;
  }
  unsigned char* der = nullptr;
  const int length = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert), &der);
  if (length <= 0 || der == nullptr) {
    return false;
  }
  const bool hashed =
      openssl_detail::Sha256HexOfDer(MakeSpan(der, static_cast<std::size_t>(length)), out);
  OPENSSL_free(der);
  return hashed;
}

std::string LastOpenSslError() {
  const unsigned long code = ERR_get_error();
  if (code == 0) {
    return std::string();
  }
  char text[256] = {0};
  ERR_error_string_n(code, text, sizeof(text));
  return std::string(text);
}

// 内存 BIO 的记录层：客户端与服务端共用。
class OpenSslStream : public TlsStream {
 public:
  OpenSslStream(Socket* tcp, SSL* ssl) : tcp_(tcp), ssl_(ssl) {
    rbio_ = BIO_new(BIO_s_mem());
    wbio_ = BIO_new(BIO_s_mem());
    if (rbio_ != nullptr && wbio_ != nullptr) {
      BIO_set_mem_eof_return(rbio_, -1);
      BIO_set_mem_eof_return(wbio_, -1);
      SSL_set_bio(ssl_, rbio_, wbio_);
      // 所有权已交给 SSL（SSL_free 会释放），这里不再持有裸指针。
      rbio_ = nullptr;
      wbio_ = nullptr;
    }
  }

  ~OpenSslStream() override { Close(); }

  Status Write(ByteSpan data) override {
    if (ssl_ == nullptr) {
      return Status::IoError;
    }
    std::size_t written = 0;
    while (written < data.size) {
      ERR_clear_error();
      const int chunk = SSL_write(ssl_, data.data + written,
                                  static_cast<int>(data.size - written > 16384 ? 16384 : data.size - written));
      if (chunk > 0) {
        written += static_cast<std::size_t>(chunk);
        const Status flushed = FlushOutgoing();
        if (!IsOk(flushed)) {
          return flushed;
        }
        continue;
      }
      const int error = SSL_get_error(ssl_, chunk);
      const Status flushed = FlushOutgoing();
      if (!IsOk(flushed)) {
        return flushed;
      }
      if (error == SSL_ERROR_WANT_WRITE || error == SSL_ERROR_WANT_READ) {
        const Status pumped = PumpIncoming(send_wait_ms_);
        if (!IsOk(pumped) && pumped != Status::Busy) {
          return pumped;
        }
        continue;
      }
      return Status::IoError;
    }
    return Status::Ok;
  }

  // 写一部分（与 Socket::SendSome / TlsStream::WriteSome 同一条契约，理由见 net.hpp）。
  // 出站字节本来就先落在内存 BIO 里（ssl 的记录层），所以这里只多两件事：
  //   1. 先把上一拍没推完的 BIO 内容推一次（不等待）；
  //   2. 推不完就不再收新的明文 —— 顺序靠 BIO 天然保住，BIO 的积压量也就有界。
  Status WriteSome(ByteSpan data, std::size_t* written) override {
    if (written == nullptr) {
      return Status::InvalidArgument;
    }
    *written = 0;
    if (ssl_ == nullptr || tcp_ == nullptr) {
      return Status::IoError;
    }
    const Status drained = DrainOutgoingOnce();
    if (!IsOk(drained)) {
      return drained;
    }
    BIO* wbio = SSL_get_wbio(ssl_);
    if (wbio == nullptr) {
      return Status::IoError;
    }
    // 出站还堵着（本层 FIFO 或 BIO 里还有没推完的记录）就不再收新明文：
    // 收进来的话它只能排在那些记录后面，要么顺序错、要么本层要无界地攒。
    if (!out_pending_.empty() || BIO_ctrl_pending(wbio) > 0 || data.size == 0) {
      return Status::Ok;
    }
    ERR_clear_error();
    const int chunk = SSL_write(ssl_, data.data,
                                static_cast<int>(data.size > 16384 ? 16384 : data.size));
    if (chunk <= 0) {
      const int error = SSL_get_error(ssl_, chunk);
      const Status after = DrainOutgoingOnce();
      if (!IsOk(after)) {
        return after;
      }
      if (error == SSL_ERROR_WANT_WRITE || error == SSL_ERROR_WANT_READ) {
        return Status::Ok;    // 0 字节：下一拍再来
      }
      return Status::IoError;
    }
    *written = static_cast<std::size_t>(chunk);
    const Status after = DrainOutgoingOnce();
    return IsOk(after) ? Status::Ok : after;
  }

  Status Read(void* out, std::size_t cap, std::size_t* got) override {
    if (got == nullptr) {
      return Status::InvalidArgument;
    }
    *got = 0;
    if (ssl_ == nullptr || out == nullptr) {
      return Status::IoError;
    }
    for (;;) {
      ERR_clear_error();
      const int chunk = SSL_read(ssl_, out, static_cast<int>(cap > 16384 ? 16384 : cap));
      if (chunk > 0) {
        *got = static_cast<std::size_t>(chunk);
        // 读也可能产生出站字节（key update / alert），顺手发出去。
        (void)FlushOutgoing();
        return Status::Ok;
      }
      const int error = SSL_get_error(ssl_, chunk);
      const Status flushed = FlushOutgoing();
      if (!IsOk(flushed)) {
        return flushed;
      }
      if (error == SSL_ERROR_WANT_READ) {
        const Status pumped = PumpIncoming(read_timeout_ms_);
        if (pumped == Status::Busy) {
          return Status::Ok;  // got = 0：与 Socket::Recv 的「还没有数据」同义
        }
        if (!IsOk(pumped)) {
          return pumped;  // Timeout 原样上抛（调用方按空轮询处理）
        }
        continue;
      }
      if (error == SSL_ERROR_WANT_WRITE) {
        continue;
      }
      return Status::IoError;  // ZERO_RETURN / SYSCALL / SSL：链路不可用
    }
  }

  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    read_timeout_ms_ = recv_ms == 0 ? 1 : recv_ms;
    send_wait_ms_ = send_ms == 0 ? 1 : send_ms;
    return Status::Ok;
  }

  std::string_view NegotiatedVersion() const override {
    if (ssl_ == nullptr) {
      return {};
    }
    switch (SSL_version(ssl_)) {
      case TLS1_3_VERSION:
        return "1.3";
      case TLS1_2_VERSION:
        return "1.2-legacy";
      default:
        return {};
    }
  }

  std::string_view PeerPin() const override { return peer_pin_; }

  void Close() override {
    if (ssl_ != nullptr) {
      SSL_free(ssl_);  // 释放 BIO 与安全上下文
      ssl_ = nullptr;
    }
  }

  // 握手循环：把 WANT_READ/WANT_WRITE 的等待变成「Send 出站 → Recv 入站」，直到预算用尽。
  Status HandshakeLoop(bool server, std::uint32_t timeout_ms) {
    if (ssl_ == nullptr) {
      return Status::Internal;
    }
    Deadline deadline = Deadline::AfterMillis(timeout_ms);
    for (;;) {
      ERR_clear_error();
      const int result = server ? SSL_accept(ssl_) : SSL_connect(ssl_);
      if (result == 1) {
        return FlushOutgoing();
      }
      const int error = SSL_get_error(ssl_, result);
      const Status flushed = FlushOutgoing();
      if (!IsOk(flushed)) {
        return flushed;
      }
      if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) {
        const std::string detail = LastOpenSslError();
        if (!detail.empty()) {
          std::fprintf(stderr, "tls: 握手失败（%s）\n", detail.c_str());
        }
        return Status::IoError;
      }
      const std::uint32_t remaining = deadline.RemainingMs();
      if (remaining == 0) {
        return Status::Timeout;
      }
      const Status pumped = PumpIncoming(remaining);
      if (!IsOk(pumped) && pumped != Status::Busy) {
        return pumped;
      }
    }
  }

  // 握手后的身份校验。返回的 Status 必须是「用户看到什么」的那一层：
  // pin 不符 → PinMismatch（不是 IoError），链里没有 CA → ChainIncomplete。
  Status VerifyPeerPin(std::string_view expected_hex, PeerPinSubject subject) {
    if (ssl_ == nullptr) {
      return Status::Internal;
    }
    const std::string expected = LowercaseAscii(expected_hex);
    if (subject != PeerPinSubject::kNone && expected.size() != 64) {
      return Status::InvalidArgument;
    }
    X509* leaf = SSL_get1_peer_certificate(ssl_);
    if (leaf == nullptr) {
      return Status::IoError;
    }
    std::string leaf_pin;
    const bool leaf_ok = SpkiPinOfCert(leaf, &leaf_pin);
    X509_free(leaf);
    if (!leaf_ok) {
      return Status::IoError;
    }
    if (subject == PeerPinSubject::kNone) {
      // 不钉身份（会话 pin 留空，方案 §P1）：身份由会话层 SRP 承担。指纹照样记下来——
      // 它既是审计字段，也是「对方是谁」唯一的来源。
      peer_pin_ = leaf_pin;
      return Status::Ok;
    }
    if (subject == PeerPinSubject::kLeaf) {
      peer_pin_ = leaf_pin;
      return leaf_pin == expected ? Status::Ok : Status::PinMismatch;
    }

    // 钉签发 CA：链里除叶子之外的任意一张都算（中间 CA 可能不止一层）。
    STACK_OF(X509)* chain = SSL_get_peer_cert_chain(ssl_);
    if (chain == nullptr || sk_X509_num(chain) < 2) {
      // 只有叶子 → 链不完整。**不**退化成钉叶子（那样一半客户端钉叶子、一半钉 CA，
      // 两边日志都写 pin 通过，是最难查的假绿）。
      return Status::ChainIncomplete;
    }
    for (int index = 1; index < sk_X509_num(chain); ++index) {
      std::string pin;
      if (SpkiPinOfCert(sk_X509_value(chain, index), &pin) && pin == expected) {
        peer_pin_ = pin;
        return Status::Ok;
      }
    }
    // 没对上：报第一个非叶子证书的 pin 便于日志比对（与 Windows 侧同口径）。
    std::string first_ca_pin;
    if (SpkiPinOfCert(sk_X509_value(chain, 1), &first_ca_pin)) {
      peer_pin_ = first_ca_pin;
    }
    return Status::PinMismatch;
  }

  void set_peer_pin(std::string pin) { peer_pin_ = std::move(pin); }

 private:
  // 推一次出站字节，**不等待**。两个缓冲按 FIFO 接力，顺序由 out_pending_ 保证：
  //   1. 本层 FIFO 里还有没送出去的字节就先推它；
  //   2. FIFO 空了才从 BIO 取下一段，推不完的尾巴放进 FIFO。
  //
  // 为什么不把尾巴塞回 BIO（第一版就是这么写的）：mem BIO 只能**尾部追加**，
  // 一旦 BIO 里已经排着后面的记录（SSL_write 连续产生多条时必然如此），塞回去的尾巴
  // 就排到了它们后面 —— 实测 4 MB 穿过一条每次只吃 4 KB 的连接，第二条记录之后流就
  // 错位，对端解密直接 IoError（用例 tls_openssl_write_some_through_a_slow_peer）。
  Status DrainOutgoingOnce() {
    if (ssl_ == nullptr || tcp_ == nullptr) {
      return Status::IoError;
    }
    if (!out_pending_.empty()) {
      std::size_t sent = 0;
      const Status status = tcp_->SendSome(
          MakeSpan(reinterpret_cast<const std::uint8_t*>(out_pending_.data()), out_pending_.size()),
          &sent);
      if (!IsOk(status)) {
        return status;
      }
      if (sent > 0) {
        out_pending_.erase(0, sent);
      }
      return Status::Ok;
    }
    BIO* wbio = SSL_get_wbio(ssl_);
    if (wbio == nullptr) {
      return Status::IoError;
    }
    if (BIO_ctrl_pending(wbio) <= 0) {
      return Status::Ok;
    }
    char buffer[16384];
    const int chunk = BIO_read(wbio, buffer, sizeof(buffer));
    if (chunk <= 0) {
      return Status::Ok;
    }
    std::size_t sent = 0;
    const Status status = tcp_->SendSome(
        MakeSpan(reinterpret_cast<const std::uint8_t*>(buffer), static_cast<std::size_t>(chunk)),
        &sent);
    if (!IsOk(status)) {
      return status;
    }
    if (sent < static_cast<std::size_t>(chunk)) {
      out_pending_.assign(buffer + sent, static_cast<std::size_t>(chunk) - sent);
    }
    return Status::Ok;
  }

  Status FlushOutgoing() {
    if (ssl_ == nullptr || tcp_ == nullptr) {
      return Status::IoError;
    }
    if (!out_pending_.empty()) {
      const Status sent = tcp_->Send(
          MakeSpan(reinterpret_cast<const std::uint8_t*>(out_pending_.data()), out_pending_.size()));
      if (!IsOk(sent)) {
        return sent;
      }
      out_pending_.clear();
    }
    BIO* wbio = SSL_get_wbio(ssl_);
    if (wbio == nullptr) {
      return Status::IoError;
    }
    char buffer[16384];
    while (BIO_ctrl_pending(wbio) > 0) {
      const int chunk = BIO_read(wbio, buffer, sizeof(buffer));
      if (chunk <= 0) {
        break;
      }
      const Status sent = tcp_->Send(MakeSpan(reinterpret_cast<const std::uint8_t*>(buffer),
                                                    static_cast<std::size_t>(chunk)));
      if (!IsOk(sent)) {
        return sent;
      }
    }
    return Status::Ok;
  }

  // 从 socket 收一段字节喂给 SSL。Busy = 收到 0 字节（对端还没发），Timeout 原样上抛。
  Status PumpIncoming(std::uint32_t timeout_ms) {
    if (ssl_ == nullptr || tcp_ == nullptr) {
      return Status::IoError;
    }
    BIO* rbio = SSL_get_rbio(ssl_);
    if (rbio == nullptr) {
      return Status::IoError;
    }
    char buffer[16384];
    std::size_t got = 0;
    (void)tcp_->SetTimeout(timeout_ms == 0 ? 1 : timeout_ms, 0);
    const Status received = tcp_->Recv(buffer, sizeof(buffer), &got);
    if (received == Status::Timeout) {
      return Status::Timeout;
    }
    if (!IsOk(received)) {
      return received;
    }
    if (got == 0) {
      return Status::Busy;
    }
    if (BIO_write(rbio, buffer, static_cast<int>(got)) <= 0) {
      return Status::IoError;
    }
    return Status::Ok;
  }

  Socket* tcp_{nullptr};  // 非拥有：所有权在 TlsSocket
  SSL* ssl_{nullptr};
  BIO* rbio_{nullptr};  // 构造期临时持有，交给 SSL 后置空
  BIO* wbio_{nullptr};
  std::uint32_t read_timeout_ms_{200};
  std::uint32_t send_wait_ms_{200};
  std::string peer_pin_;
  /**
   * 已经加密、还没交给内核的字节（按记录顺序）。
   *
   * 为什么需要它：mem BIO 只能尾部追加，推不完的尾巴塞回去会排到后面的记录之后（见
   * DrainOutgoingOnce）。这份 FIFO 与 Windows 侧的 `out_pending_` 是同一条设计：
   * 谁都不能越过它去写后面的字节。
   */
  std::string out_pending_;
};

SSL_CTX* NewClientContext() {
  SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
  if (ctx == nullptr) {
    return nullptr;
  }
  SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION);
  SSL_CTX_set_max_proto_version(ctx, TLS1_3_VERSION);
  // 信任锚是 pin 而不是 CA 链：自签证书没有可信 CA，开启链校验只会让「pin 对但链不可信」
  // 变成失败。真正的身份判据在 VerifyPeerPin 里，且失败一定发生在交出流之前。
  SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);
  SSL_CTX_set_mode(ctx, SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER | SSL_MODE_ENABLE_PARTIAL_WRITE);
  return ctx;
}

class OpenSslClient final : public TlsProvider {
 public:
  OpenSslClient() = default;
  ~OpenSslClient() override { Close(); }

  Status Handshake(Socket* tcp, const char* target_name, std::string_view expected_spki_pin_sha256_hex,
                   PeerPinSubject pin_subject, std::uint32_t timeout_ms) override {
    // 钉身份必须有 pin，不钉（kNone）必须没有 pin：自相矛盾的配置直接拒绝，不猜调用方想哪个。
    const bool pin_required = pin_subject != PeerPinSubject::kNone;
    if (tcp == nullptr || pin_required != !expected_spki_pin_sha256_hex.empty()) {
      return Status::InvalidArgument;
    }
    if (stream_ != nullptr) {
      return Status::Busy;  // 一次握手，重复调用不重建
    }
    ctx_.reset(NewClientContext());
    if (ctx_ == nullptr) {
      return Status::Internal;
    }
    SSL* ssl = SSL_new(ctx_.get());
    if (ssl == nullptr) {
      return Status::Internal;
    }
    SSL_set_connect_state(ssl);
    if (target_name != nullptr && target_name[0] != '\0') {
      // SNI 只影响服务端的证书选择，不参与我们的判据（钉 SPKI）。带上它是为了让
      // 将来换成真实 CA 的部署不用改客户端。
      (void)SSL_set_tlsext_host_name(ssl, target_name);
    }
    stream_ = std::make_unique<OpenSslStream>(tcp, ssl);
    stream_->SetTimeout(200, 200);
    const Status handshaked = stream_->HandshakeLoop(false, timeout_ms);
    if (!IsOk(handshaked)) {
      stream_->Close();
      stream_.reset();
      return handshaked;
    }
    const Status verified = stream_->VerifyPeerPin(expected_spki_pin_sha256_hex, pin_subject);
    if (!IsOk(verified)) {
      stream_->Close();
      stream_.reset();
      return verified;
    }
    if (stream_->NegotiatedVersion() != "1.3") {
      // 版本纪律：不是 1.3 就不交付（与 Schannel 侧「握手后复核协议」同一条）。
      stream_->Close();
      stream_.reset();
      return Status::NotSupported;
    }
    return Status::Ok;
  }

  Status Write(ByteSpan data) override { return stream_ == nullptr ? Status::IoError : stream_->Write(data); }
  // TlsProvider 继承 TlsStream，所以会话热循环用的 WriteSome 也必须在这里转发一份：
  // 少了它 OpenSslClient 就是抽象类，Linux 侧编不过（Windows 侧是另一份实现，看不出来）。
  Status WriteSome(ByteSpan data, std::size_t* written) override {
    return stream_ == nullptr ? Status::IoError : stream_->WriteSome(data, written);
  }
  Status Read(void* out, std::size_t cap, std::size_t* got) override {
    return stream_ == nullptr ? Status::IoError : stream_->Read(out, cap, got);
  }
  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    return stream_ == nullptr ? Status::IoError : stream_->SetTimeout(recv_ms, send_ms);
  }
  std::string_view NegotiatedVersion() const override {
    return stream_ == nullptr ? std::string_view() : stream_->NegotiatedVersion();
  }
  std::string_view PeerPin() const override {
    return stream_ == nullptr ? std::string_view() : stream_->PeerPin();
  }
  void Close() override {
    if (stream_ != nullptr) {
      stream_->Close();
      stream_.reset();
    }
    ctx_.reset();
  }

 private:
  struct CtxDeleter {
    void operator()(SSL_CTX* ctx) const {
      if (ctx != nullptr) {
        SSL_CTX_free(ctx);
      }
    }
  };
  std::unique_ptr<SSL_CTX, CtxDeleter> ctx_;
  std::unique_ptr<OpenSslStream> stream_;
};

class OpenSslServerProvider final : public TlsServerProvider {
 public:
  explicit OpenSslServerProvider(SSL_CTX* ctx, std::string required_client_pin)
      : ctx_(ctx), required_client_pin_(std::move(required_client_pin)) {}

  Status HandshakeServer(Socket* tcp, std::uint32_t timeout_ms, TlsStream** out) override {
    if (out != nullptr) {
      *out = nullptr;
    }
    if (tcp == nullptr || out == nullptr || ctx_ == nullptr) {
      return Status::InvalidArgument;
    }
    SSL* ssl = SSL_new(ctx_);
    if (ssl == nullptr) {
      return Status::Internal;
    }
    SSL_set_accept_state(ssl);
    std::unique_ptr<OpenSslStream> stream(new OpenSslStream(tcp, ssl));
    stream->SetTimeout(200, 200);
    const Status handshaked = stream->HandshakeLoop(true, timeout_ms);
    if (!IsOk(handshaked)) {
      stream->Close();
      return handshaked;
    }
    if (!required_client_pin_.empty()) {
      // 双向认证：客户端证书的 SPKI 必须与配置的 pin 一致，失败在交流出之前。
      const Status verified = stream->VerifyPeerPin(required_client_pin_, PeerPinSubject::kLeaf);
      if (!IsOk(verified)) {
        stream->Close();
        return verified;
      }
    }
    if (stream->NegotiatedVersion() != "1.3") {
      stream->Close();
      return Status::NotSupported;
    }
    *out = stream.release();
    return Status::Ok;
  }

 private:
  SSL_CTX* ctx_{nullptr};  // 非拥有：身份对象持有
  std::string required_client_pin_;
};

// 自签身份：进程内生成 EC P-256 证书。私钥只在本进程内存里（与 Windows 侧的
// 「进程内一次性自签」同口径：开发/自动化用，不是部署身份）。
bool BuildSelfSignedIdentity(EVP_PKEY** out_key, X509** out_cert) {
  EVP_PKEY* key = EVP_EC_gen("P-256");
  if (key == nullptr) {
    return false;
  }
  X509* cert = X509_new();
  if (cert == nullptr) {
    EVP_PKEY_free(key);
    return false;
  }
  ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
  X509_gmtime_adj(X509_getm_notBefore(cert), 0);
  X509_gmtime_adj(X509_getm_notAfter(cert), 60L * 60L * 24L * 365L);
  X509_set_pubkey(cert, key);
  X509_NAME* name = X509_get_subject_name(cert);
  X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                             reinterpret_cast<const unsigned char*>("nycdesk-session"), -1, -1, 0);
  X509_set_issuer_name(cert, name);
  if (X509_sign(cert, key, EVP_sha256()) == 0) {
    X509_free(cert);
    EVP_PKEY_free(key);
    return false;
  }
  *out_key = key;
  *out_cert = cert;
  return true;
}

// PFX（PKCS#12）→ 证书 + 私钥。部署身份的路径：私钥来自运维签发的文件，不由本进程生成。
bool LoadPfxIdentity(const std::string& path, const std::string& password, EVP_PKEY** out_key,
                     X509** out_cert) {
  FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) {
    std::fprintf(stderr, "tls: 打不开 PKCS#12 %s\n", path.c_str());
    return false;
  }
  PKCS12* p12 = d2i_PKCS12_fp(file, nullptr);
  std::fclose(file);
  if (p12 == nullptr) {
    std::fprintf(stderr, "tls: %s 不是合法的 PKCS#12\n", path.c_str());
    return false;
  }
  EVP_PKEY* key = nullptr;
  X509* cert = nullptr;
  STACK_OF(X509)* extra = nullptr;
  const int ok = PKCS12_parse(p12, password.c_str(), &key, &cert, &extra);
  PKCS12_free(p12);
  if (extra != nullptr) {
    sk_X509_pop_free(extra, X509_free);
  }
  if (ok != 1 || key == nullptr || cert == nullptr) {
    std::fprintf(stderr, "tls: PKCS#12 里没有可用的证书+私钥（密码错？）\n");
    if (key != nullptr) {
      EVP_PKEY_free(key);
    }
    if (cert != nullptr) {
      X509_free(cert);
    }
    return false;
  }
  *out_key = key;
  *out_cert = cert;
  return true;
}

class OpenSslServerIdentity final : public TlsServerIdentity {
 public:
  OpenSslServerIdentity() = default;
  ~OpenSslServerIdentity() override {
    if (ctx_ != nullptr) {
      SSL_CTX_free(ctx_);
      ctx_ = nullptr;
    }
    if (key_ != nullptr) {
      EVP_PKEY_free(key_);
      key_ = nullptr;
    }
    if (cert_ != nullptr) {
      X509_free(cert_);
      cert_ = nullptr;
    }
  }

  Status Load(const TlsServerIdentityOptions& options) {
    const bool loaded = options.pfx_path.empty()
                            ? BuildSelfSignedIdentity(&key_, &cert_)
                            : LoadPfxIdentity(options.pfx_path, options.pfx_password, &key_, &cert_);
    if (!loaded) {
      return Status::IoError;
    }
    std::string pin;
    if (!SpkiPinOfCert(cert_, &pin)) {
      return Status::Internal;
    }
    pin_ = pin;
    required_client_pin_ = LowercaseAscii(options.require_client_pin_sha256_hex);

    ctx_ = SSL_CTX_new(TLS_server_method());
    if (ctx_ == nullptr) {
      return Status::Internal;
    }
    SSL_CTX_set_min_proto_version(ctx_, TLS1_3_VERSION);
    SSL_CTX_set_max_proto_version(ctx_, TLS1_3_VERSION);
    // 握手后**不发** TLS 1.3 NewSessionTicket。这不是性能选项，是跨平台互操作要求：
    // Windows Schannel 收到握后票据会把整条连接判成「消息意外或格式错误」
    // （SEC_E_ILLEGAL_MESSAGE 0x80090317），现象是握手成功、pin 也验过，然后一帧都收不到。
    //
    // 两条缺一不可：TLS 1.3 下 SSL_OP_NO_TICKET 只影响「复用状态票据」，真正决定服务端
    // 发几条的是 SSL_CTX_set_num_tickets —— 只设前者仍然会看到票数 > 0
    // （2026-11-30 实测：只加 NO_TICKET 时 tickets seen=2，加了 num_tickets(0) 才是 0）。
    // 本产品每次会话都完整握手，票据没有收益。任何用 OpenSSL 当服务端的平台都要这么做，
    // 否则 Windows 主控连不上（见 docs/linux-host.md 的「TLS 1.3 与 Windows 主控互操作」）。
    SSL_CTX_set_options(ctx_, SSL_OP_NO_TICKET);
    SSL_CTX_set_num_tickets(ctx_, 0);
    if (SSL_CTX_use_certificate(ctx_, cert_) != 1 || SSL_CTX_use_PrivateKey(ctx_, key_) != 1) {
      return Status::Internal;
    }
    // 双向认证：要求客户端出示证书。**不用** OpenSSL 的链校验做判据（自签没有链），
    // 真正的判据是握手后的 SPKI pin 比对（见 OpenSslServerProvider）。
    SSL_CTX_set_verify(ctx_, required_client_pin_.empty() ? SSL_VERIFY_NONE : SSL_VERIFY_PEER,
                       [](int, X509_STORE_CTX*) { return 1; });
    return Status::Ok;
  }

  std::string_view SpkiPin() const override { return pin_; }

  Status MakeProvider(TlsServerProvider** out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    *out = nullptr;
    if (ctx_ == nullptr) {
      return Status::Internal;
    }
    *out = new OpenSslServerProvider(ctx_, required_client_pin_);
    return Status::Ok;
  }

 private:
  SSL_CTX* ctx_{nullptr};
  EVP_PKEY* key_{nullptr};
  X509* cert_{nullptr};
  std::string pin_;
  std::string required_client_pin_;
};

}  // namespace

Status CreateTlsServerIdentity(const TlsServerIdentityOptions& options, TlsServerIdentity** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  std::unique_ptr<OpenSslServerIdentity> identity(new OpenSslServerIdentity());
  const Status loaded = identity->Load(options);
  if (!IsOk(loaded)) {
    return loaded;
  }
  *out = identity.release();
  return Status::Ok;
}

// 建连 + 握手的便捷入口（信令客户端与 relay 用它）。与 Windows 侧同名同语义：
// 失败时 *out 保持 nullptr，错误码区分 PinMismatch / ChainIncomplete / IoError / Timeout。
Status DialTls(const Endpoint& endpoint, std::string_view spki_pin_sha256_hex, std::uint32_t timeout_ms,
               Socket** out, std::string* negotiated_version, PeerPinSubject pin_subject,
               std::string* observed_peer_pin) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  // 没有 pin 的 TLS 等于「信任任何能出示自签证书的对端」，对信令链路不可接受。
  // 会话通道唯一的例外是 kNone（会话 pin 留空，身份交给 SRP），且它必须真的是空 pin；
  // 钉身份却给空 pin 与不钉却给 pin 一样，都是自相矛盾的配置。
  const bool pin_required = pin_subject != PeerPinSubject::kNone;
  if (pin_required != !spki_pin_sha256_hex.empty()) {
    return Status::InvalidArgument;
  }
  Socket* tcp = nullptr;
  const Status dialed = Dial(endpoint, timeout_ms, &tcp);
  if (!IsOk(dialed) || tcp == nullptr) {
    return IsOk(dialed) ? Status::IoError : dialed;
  }
  std::unique_ptr<Socket> guard(tcp);
  TlsProvider* raw_provider = nullptr;
  const Status created = CreateTlsProvider(&raw_provider);
  if (!IsOk(created) || raw_provider == nullptr) {
    return IsOk(created) ? Status::Internal : created;
  }
  std::unique_ptr<TlsProvider> provider(raw_provider);
  // 建连与握手共用一个预算：慢的 TCP 建连不该把握手时间额外续上。
  const Deadline deadline = Deadline::AfterMillis(timeout_ms);
  const Status handshaked =
      provider->Handshake(tcp, endpoint.host, spki_pin_sha256_hex, pin_subject, deadline.RemainingMs());
  if (!IsOk(handshaked)) {
    // 先取指纹再放掉 provider：失败路径的「对方是谁」只存在于那条流里（NYCD-118）。
    if (observed_peer_pin != nullptr) {
      observed_peer_pin->assign(provider->PeerPin());
    }
    return handshaked;
  }
  if (negotiated_version != nullptr) {
    *negotiated_version = std::string(provider->NegotiatedVersion());
  }
  *out = new TlsSocket(std::move(guard), std::move(provider));
  return Status::Ok;
}

Status CreateTlsProvider(TlsProvider** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  *out = new OpenSslClient();
  return Status::Ok;
}

}  // namespace transport
}  // namespace nycdesk
