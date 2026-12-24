// TLS 传输的 Linux 实现（OpenSSL 3.x）：客户端 provider + 服务端 provider + 服务端身份。
//
// 为什么 Linux 侧一直缺这一块：Schannel 的实现（native/win_media/tls_schannel*.cpp）用的是
// Windows 的 SSPI 凭据模型，Linux 没有对应物；没有它，`nycdesk_host` 只能在明文下跑，
// 「身份/TLS 与 Windows 同口径」就不成立（docs 与 README 都把这条记成阻塞项）。
//
// 三条与 Windows 侧**必须逐条对齐**的纪律：
//   1. **pin 校验在握手内部**：客户端在 SSL_connect 成功之后、把流交给调用方之前比对
//      SPKI SHA-256；不符返回 PinMismatch，流一律不外泄。服务端在 SSL_accept 之后、
//      交出流之前做同一件事（双向认证时）。pin 匹配只是**必要条件**：钉中间 CA 时
//      还必须验证叶子确实由被 pin 的那张 CA 签发（见 VerifyPeerPin 与 NYCD-254）。
//   2. **只许 TLS 1.3**：min/max proto 都钉在 TLS1_3_VERSION。1.2-legacy 的降级只在
//      Schannel 没有 1.3 的机器上存在，OpenSSL 3.x 没有这个借口。
//   3. **钉的对象有两种口径**（D-053）：信令钉**签发叶子的那张 CA**（对端必须把它随链
//      一起发出来，且它必须真的能验过叶子的签名），会话钉叶子。链里只有叶子却要求钉 CA
//      → ChainIncomplete，**绝不**退化成钉叶子。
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

#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/hex.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/secure_file.hpp"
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

// 对端出示的链里，**真正签发 leaf** 的那张证书（`SSL_get_peer_cert_chain` 的元素）。
//
// 判据只能是签名：链的顺序由对端起，issuer/subject 名字也是对端自己填的，只有"谁能签出
// 这段签名"不可伪造。只比 SPKI 不比签发是 P0（NYCD-254）：攻击者拿**真 CA 证书**（公开
// 字节，SPKI 与 pin 相符）+ 一张**自签叶子**就能过 pin，日志还会写"pin 匹配"，而信令/
// 会话身份已经落到攻击者手里。
//
// Windows 侧同一判据是 CryptVerifyCertificateSignatureEx（tls_schannel.cpp 的
// FindPresentedIssuer），Go 侧是 x509.CheckSignatureFrom（secure.IssuingCA）。
X509* FindPresentedIssuer(X509* leaf, STACK_OF(X509)* chain) {
  if (leaf == nullptr || chain == nullptr) {
    return nullptr;
  }
  for (int index = 0; index < sk_X509_num(chain); ++index) {
    X509* candidate = sk_X509_value(chain, index);
    // 自签叶子"签发"的是它自己：把它算成签发者，钉中间 CA 就静默退化成了钉叶子。
    if (candidate == nullptr || X509_cmp(candidate, leaf) == 0) {
      continue;
    }
    EVP_PKEY* key = X509_get_pubkey(candidate);
    if (key == nullptr) {
      continue;
    }
    const int signed_by_this = X509_verify(leaf, key);
    EVP_PKEY_free(key);
    if (signed_by_this == 1) {
      return candidate;
    }
  }
  return nullptr;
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
  // pin 不符 → PinMismatch（不是 IoError），链里没有签发者 → ChainIncomplete。
  Status VerifyPeerPin(std::string_view expected_hex, PeerPinSubject subject) {
    if (ssl_ == nullptr) {
      return Status::Internal;
    }
    const std::string expected = LowercaseAscii(expected_hex);
    const bool pin_required = PeerPinRequiresExpectedValue(subject);
    if (pin_required != (expected.size() == 64)) {
      return Status::InvalidArgument;
    }
    X509* const leaf = SSL_get1_peer_certificate(ssl_);
    if (leaf == nullptr) {
      return Status::IoError;
    }
    // 钉中间 CA 时"谁签发了叶子"要用到叶子，所以整条判据走完才放。
    std::unique_ptr<X509, decltype(&X509_free)> leaf_guard(leaf, &X509_free);
    std::string leaf_pin;
    if (!SpkiPinOfCert(leaf, &leaf_pin)) {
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

    // 正式信令 pin 与 TOFU 探测都先从对端**实际出示**的证书里找出真正签发叶子的 CA。
    // 观察模式只返回该 CA 的 SPKI；正式模式再比较 pin。不能先按 pin 找证书、再假定它是签发者：
    // 那正是 NYCD-254 的漏洞。
    STACK_OF(X509)* chain = SSL_get_peer_cert_chain(ssl_);
    if (chain == nullptr || sk_X509_num(chain) < 2) {
      // 只有叶子 → 链不完整。**不**退化成钉叶子（那样一半客户端钉叶子、一半钉 CA，
      // 两边日志都写 pin 通过，是最难查的假绿）。
      std::fprintf(stderr, "tls: 对端只发了叶子证书，没有随链发中间 CA（TLS_CHAIN_INCOMPLETE）\n");
      return Status::ChainIncomplete;
    }
    X509* issuer = FindPresentedIssuer(leaf, chain);
    if (issuer == nullptr) {
      // 链上有别的证书，但没有一张签发了这张叶子。两种来源、同一个结论：
      //   * 服务端把签发 CA 漏掉了（原来的 ChainIncomplete）；
      //   * 「真 CA + 自签/外来叶子」的冒充形态（NYCD-254）。
      // 与 Windows 侧（FindPresentedIssuer 返回 ChainIncomplete）同口径：身份类失败，
      // 既不许过，也不许退化成比叶子。
      std::fprintf(stderr, "tls: 对端出示的 %d 张证书没有一张签发了叶子（TLS_CHAIN_INCOMPLETE）\n",
                   sk_X509_num(chain));
      return Status::ChainIncomplete;
    }
    std::string issuer_pin;
    if (!SpkiPinOfCert(issuer, &issuer_pin)) {
      return Status::IoError;
    }
    // 「对方是 X，你配置的是 Y」必须同时出现：错 pin 的用户唯一能做的就是把配置改成 X
    // （与 Windows 侧 tls_schannel.cpp 的 TLS_PIN_MISMATCH 日志同一口径）。
    peer_pin_ = issuer_pin;
    if (!pin_required) {
      // kIssuerCAObserved：验证真实签发关系后，只返回中间 CA SPKI 供 TOFU 展示与确认。
      return Status::Ok;
    }
    if (issuer_pin == expected) {
      return Status::Ok;
    }
    std::fprintf(stderr, "tls: SPKI pin 不匹配（TLS_PIN_MISMATCH，对象=中间CA）：对面是 %s，你配置的是 %s\n",
                 issuer_pin.c_str(), expected.c_str());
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
      // *sent 的字节已经交给本层，无论 Ok 还是 Busy 都不许再发（见 Socket::SendSome 契约）。
      if (sent > 0) {
        out_pending_.erase(0, sent);
      }
      if (status == Status::Busy) {
        return Status::Ok;
      }
      return IsOk(status) ? Status::Ok : status;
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
    if (sent < static_cast<std::size_t>(chunk)) {
      out_pending_.assign(buffer + sent, static_cast<std::size_t>(chunk) - sent);
    }
    if (status == Status::Busy) {
      return Status::Ok;
    }
    return IsOk(status) ? Status::Ok : status;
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
  // 这里**只**跳过两件事：OpenSSL 内置的证书路径校验（信任锚是 pin，没有 CA 库可依）与
  // 主机名校验（连的是 IP，身份由 pin 承担）。它**不**跳过签发校验：钉中间 CA 时
  // VerifyPeerPin 用 X509_verify 逐张检查对端出示的证书，确认叶子确实由被 pin 的那张 CA
  // 签发，不过就返回身份类错误（NYCD-254）。失败仍然发生在交出流之前，调用方没有
  // "忘了校验"的机会。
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
    // 正式钉身份必须有 pin；kNone（SRP）与 kIssuerCAObserved（TOFU）必须为空 pin。
    const bool pin_required = PeerPinRequiresExpectedValue(pin_subject);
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
      // 失败路径也要留下「对面是谁」（tls_provider.hpp 的 PeerPin 契约、DialTls 的
      // observed_peer_pin 出参）：错 pin 的用户唯一的出路是把配置改成实际指纹。
      // 析构流之后那个指纹就没了，所以销毁之前先抄出来 —— Windows 侧是同一个语义
      // （它清理安全上下文时 peer_pin_ 仍然留着）。
      observed_pin_.assign(stream_->PeerPin());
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
    // 握手失败后流已经销毁：指纹从 observed_pin_ 里读（见 Handshake 的失败路径）。
    return stream_ == nullptr ? std::string_view(observed_pin_) : stream_->PeerPin();
  }
  void Close() override {
    if (stream_ != nullptr) {
      stream_->Close();
      stream_.reset();
    }
    ctx_.reset();
    observed_pin_.clear();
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
  std::string observed_pin_;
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
bool BuildSelfSignedIdentity(const char* subject_cn, long validity_days, EVP_PKEY** out_key,
                             X509** out_cert) {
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
  X509_gmtime_adj(X509_getm_notAfter(cert), 60L * 60L * 24L * validity_days);
  X509_set_pubkey(cert, key);
  X509_NAME* name = X509_get_subject_name(cert);
  X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                             reinterpret_cast<const unsigned char*>(subject_cn), -1, -1, 0);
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

// PFX（PKCS#12）→ 证书 + 私钥 + **随链的额外证书**。部署身份的路径：私钥来自运维签发的文件，
// 不由本进程生成。
//
// 为什么要把 extra 交出去（D-053）：钉中间 CA 的主控端要求服务端**把签发叶子的 CA 随叶子
// 一起发出来**，发不出来就是 TLS_CHAIN_INCOMPLETE。改前这里把 `PKCS12_parse` 的 extra 直接
// 释放，于是 Linux 宿主永远只发叶子 —— 一个 pin 中间 CA 的主控端连它必然失败，而 Windows 侧
// （Schannel 把 PFX 里的链一起带上）没有这个问题。
bool LoadPfxIdentity(const std::string& path, const std::string& password, EVP_PKEY** out_key,
                     X509** out_cert, std::vector<X509*>* out_extra) {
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
  if (ok != 1 || key == nullptr || cert == nullptr) {
    std::fprintf(stderr, "tls: PKCS#12 里没有可用的证书+私钥（密码错？）\n");
    if (extra != nullptr) {
      sk_X509_pop_free(extra, X509_free);
    }
    if (key != nullptr) {
      EVP_PKEY_free(key);
    }
    if (cert != nullptr) {
      X509_free(cert);
    }
    return false;
  }
  if (extra != nullptr) {
    // 栈里的证书所有权本来归本函数。要链的调用方把它们接走（自己释放），
    // 不要链的（持久身份自签，没有链）就地释放 —— 只释放栈容器，不删证书本体。
    for (int index = 0; index < sk_X509_num(extra); ++index) {
      X509* item = sk_X509_value(extra, index);
      if (item == nullptr) {
        continue;
      }
      // 有的 PKCS#12 会把叶子也塞进 extra：再带一遍没有意义，且 "叶子签发自己" 会让
      // 客户端的签发校验多出一条假候选。同一张证书按 DER 比（X509_cmp）而不是比指针。
      if (out_extra != nullptr && X509_cmp(item, cert) != 0) {
        out_extra->push_back(item);
      } else {
        X509_free(item);
      }
    }
    sk_X509_free(extra);
  }
  *out_key = key;
  *out_cert = cert;
  return true;
}

// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// 持久身份（NYCD-171）：`<base>.pfx`（PKCS#12，证书+私钥，文件 0600）
// ---------------------------------------------------------------------------
//
// 与 Windows 侧**同一个文件格式、同一条纪律**，理由：
//   1. 首次启动生成并落盘，之后复用同一份 —— pin 跨重启不变，主控端的 TOFU 判据才成立；
//   2. 文件不自洽（解析失败/公私钥不配对/自签名无效/已过期）一律**失败**，
//      绝不静默重建：静默重建 = 悄悄换身份，主控端会把它判成攻击；
//   3. 文件里就有私钥，所以边界是文件权限（Linux 0600 / Windows DACL），读回时过宽就收窄，
//      收不窄就失败。
//
// 为什么是 PFX 而不是 PEM 证书 + PEM 私钥：两个平台要能用**同一个备份/删除动作**处置身份，
// 而"备份哪两个文件、哪个丢了算半套"是用户最容易做错的一步。代价必须说清楚：私钥因此
// 变成可导出的（文件里就有），保护边界从内核级"不可导出"降为文件权限 —— 这是持久身份
// 必须落盘时的必然取舍。

std::string StoredIdentityPfxPath(const std::string& base_path) { return base_path + ".pfx"; }

bool MakeParentDirectory(const std::string& path, std::string* error) {
  std::filesystem::path parent = std::filesystem::path(path).parent_path();
  if (parent.empty()) {
    return true;
  }
  std::error_code code;
  std::filesystem::create_directories(parent, code);
  if (code) {
    if (error != nullptr) {
      *error = "无法创建身份目录 " + parent.u8string() + "：" + code.message();
    }
    return false;
  }
  return true;
}

// 身份文件里就装着私钥：0600 是边界本身（与本机设备身份的文件口径一致）。
// 过宽就收窄（老版本/手工拷贝留下的），收不窄就失败 —— 读得到但别人也读得到不是可用性问题。
bool EnforceIdentityPermissions(const std::string& path, std::string* error) {
  struct stat info;
  if (::stat(path.c_str(), &info) != 0) {
    if (error != nullptr) {
      *error = "stat 身份文件失败：" + path;
    }
    return false;
  }
  if ((info.st_mode & 0777) == 0600) {
    return true;
  }
  if (::chmod(path.c_str(), 0600) != 0) {
    if (error != nullptr) {
      *error = "身份文件权限过宽且无法收窄到 0600：" + path;
    }
    return false;
  }
  return true;
}

// 证书+私钥一起写成 PKCS#12，口令为空（保护边界是文件权限，见上）。
bool SaveIdentityPfx(const std::string& path, EVP_PKEY* key, X509* cert, std::string* error) {
  PKCS12* pfx = PKCS12_create(nullptr, "NYCDesk Host", key, cert, nullptr, 0, 0, 0, 0, 0);
  if (pfx == nullptr) {
    if (error != nullptr) {
      *error = "封装身份文件失败（PKCS12_create）";
    }
    return false;
  }
  unsigned char* der = nullptr;
  const int length = i2d_PKCS12(pfx, &der);
  PKCS12_free(pfx);
  if (length <= 0 || der == nullptr) {
    if (error != nullptr) {
      *error = "序列化身份文件失败（i2d_PKCS12）";
    }
    return false;
  }
  const Status written =
      crypto::WriteFileAtomically(path, std::string(reinterpret_cast<const char*>(der),
                                                    static_cast<std::size_t>(length)));
  OPENSSL_free(der);
  if (!IsOk(written)) {
    if (error != nullptr) {
      *error = "身份文件写盘失败（" + path + "）：" + StatusName(written) + "；检查目录权限后重启";
    }
    return false;
  }
  return true;
}

// 返回 false 时 error 里是**可处置**的原因（备份/删除哪一个文件），调用方原样交给用户。
bool LoadStoredIdentity(const std::string& base_path, EVP_PKEY** out_key, X509** out_cert,
                        bool* created, std::string* error) {
  if (created != nullptr) {
    *created = false;
  }
  const std::string pfx_path = StoredIdentityPfxPath(base_path);
  if (!MakeParentDirectory(pfx_path, error)) {
    return false;
  }
  // 跨进程互斥：两个宿主同时首次启动时，谁先建谁就是身份，另一个必须用同一份，
  // 不能各生成一把钥匙然后互相覆盖（那样盘上会留下一个必然失败的坏文件）。
  crypto::FileLock lock;
  const Status locked = lock.Acquire(base_path + ".lock", 5000);
  if (!IsOk(locked)) {
    if (error != nullptr) {
      *error = "拿不到身份文件锁（" + base_path + ".lock）：" + StatusName(locked);
    }
    return false;
  }

  struct stat info;
  const bool exists = ::stat(pfx_path.c_str(), &info) == 0;
  if (!exists) {
    EVP_PKEY* key = nullptr;
    X509* cert = nullptr;
    if (!BuildSelfSignedIdentity("NYCDesk Host", 3650, &key, &cert)) {
      if (error != nullptr) {
        *error = "生成本机会话身份失败（OpenSSL 无法生成 EC P-256 自签证书）";
      }
      return false;
    }
    const bool saved = SaveIdentityPfx(pfx_path, key, cert, error);
    EVP_PKEY_free(key);
    X509_free(cert);
    if (!saved) {
      if (error != nullptr) {
        *error = "身份文件落盘失败（" + pfx_path + "）；检查目录权限后重启";
      }
      return false;
    }
    // 写完再读回来：落盘的文件本身必须能被同一套加载路径读出来，否则"写成功、下次起不来"
    // 会在下一次启动才暴露。
    if (!LoadPfxIdentity(pfx_path, std::string(), out_key, out_cert, nullptr)) {
      if (error != nullptr) {
        *error = "身份文件写完后读回失败（" + pfx_path + "）；备份后删掉它重启会重新生成";
      }
      return false;
    }
    if (created != nullptr) {
      *created = true;
    }
  } else if (!LoadPfxIdentity(pfx_path, std::string(), out_key, out_cert, nullptr)) {
    if (error != nullptr) {
      *error = "会话身份文件不可用（" + pfx_path +
               "）：文件损坏或不是 PKCS#12；备份后删掉它重启才会生成新身份（主控端需重新确认指纹）";
    }
    return false;
  }

  EVP_PKEY* public_key = X509_get0_pubkey(*out_cert);
  if (!EnforceIdentityPermissions(pfx_path, error) || public_key == nullptr ||
      X509_verify(*out_cert, public_key) != 1) {
    if (error != nullptr && error->empty()) {
      *error = "身份证书的自签名验不过（文件被改动或写坏了）：" + pfx_path + "；备份后删掉它重启才会生成新身份";
    }
    EVP_PKEY_free(*out_key);
    X509_free(*out_cert);
    *out_key = nullptr;
    *out_cert = nullptr;
    return false;
  }
  if (X509_cmp_current_time(X509_get0_notAfter(*out_cert)) < 0) {
    if (error != nullptr) {
      *error = "身份证书已过期：" + pfx_path + "；删掉它重启会生成新身份（主控端需重新确认指纹）";
    }
    EVP_PKEY_free(*out_key);
    X509_free(*out_cert);
    *out_key = nullptr;
    *out_cert = nullptr;
    return false;
  }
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
    for (X509* item : extra_certs_) {
      X509_free(item);
    }
    extra_certs_.clear();
  }

  Status Load(const TlsServerIdentityOptions& options, TlsServerIdentityInfo* info) {
    bool loaded = false;
    if (!options.pfx_path.empty()) {
      loaded = LoadPfxIdentity(options.pfx_path, options.pfx_password, &key_, &cert_, &extra_certs_);
      if (!loaded) {
        if (info != nullptr) {
          info->error = "读取 PKCS#12 失败（密码错或文件不是 PKCS#12）：" + options.pfx_path;
        }
        return Status::InvalidArgument;
      }
    } else if (!options.stored_identity_path.empty()) {
      bool created = false;
      std::string error;
      loaded = LoadStoredIdentity(options.stored_identity_path, &key_, &cert_, &created, &error);
      if (!loaded) {
        if (info != nullptr) {
          info->error = error;
        }
        return Status::InvalidArgument;
      }
      if (info != nullptr) {
        info->created_first_time = created;
        info->identity_file = StoredIdentityPfxPath(options.stored_identity_path);
      }
    } else {
      loaded = BuildSelfSignedIdentity("nycdesk-session", 365, &key_, &cert_);
      if (!loaded) {
        return Status::IoError;
      }
    }
    std::string pin;
    if (!SpkiPinOfCert(cert_, &pin)) {
      return Status::Internal;
    }
    pin_ = pin;
    // 与 Windows 侧同一口径：给了 --tls-client-pin 就必须是 64 位 hex，非法值启动期即拒；
    // 空串仍表示不要求客户端证书（CLI 层拒绝 `--tls-client-pin ""`，NYCD-351 N-04）。
    if (!options.require_client_pin_sha256_hex.empty() &&
        !IsSha256PinHex(options.require_client_pin_sha256_hex)) {
      if (info != nullptr) {
        info->error = "服务端要求客户端 pin，但值不是 64 位 hex";
      }
      return Status::InvalidArgument;
    }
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
    // 把 PFX 里的签发 CA 随叶子一起发出去（D-053）：钉中间 CA 的主控端**必须**收到它，
    // 否则它在自己那一侧会算不出签发者，报 TLS_CHAIN_INCOMPLETE —— 而这个失败发生在客户端，
    // 服务端日志里只看到「握手完成」，是最难查的一类。
    // add1 增加引用计数：证书所有权仍在本对象（析构里统一释放），ctx 只借。
    // 用 add1_chain_cert 而不是 add_extra_chain_cert：前者是 1.1.0 起的显式"引用计数 +1"
    // 口径，后者在 3.0 里没有 add1 变体，所有权语义要靠文档推断 —— 这条路径不值得赌。
    for (X509* item : extra_certs_) {
      if (SSL_CTX_add1_chain_cert(ctx_, item) != 1) {
        return Status::Internal;
      }
    }
    // 双向认证：要求客户端出示证书。这里**不**做链校验、也不做签发校验，理由与客户端路径
    // 的区别必须写清：会话通道的身份是进程内一次性**自签叶子**（没有 CA、没有链），被 pin
    // 的对象就是这张叶子本身 —— 比对它的 SPKI 等于比对它唯一的公钥，不存在"谁签发了它"
    // 这一层。客户端钉中间 CA 时相反：pin 指向的是签发者，必须验签发（VerifyPeerPin）。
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
  // PFX 里除叶子之外的证书（运维签发的中间 CA）。挂在 ctx 上随链发出，析构时释放。
  std::vector<X509*> extra_certs_;
};

}  // namespace

Status CreateTlsServerIdentity(const TlsServerIdentityOptions& options, TlsServerIdentity** out,
                                TlsServerIdentityInfo* info) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (info != nullptr) {
    *info = TlsServerIdentityInfo();
  }
  std::unique_ptr<OpenSslServerIdentity> identity(new OpenSslServerIdentity());
  const Status loaded = identity->Load(options, info);
  if (!IsOk(loaded)) {
    return loaded;
  }
  *out = identity.release();
  return Status::Ok;
}

Status DeleteStoredTlsIdentity(const std::string& base_path, std::string* error) {
  if (base_path.empty()) {
    if (error != nullptr) {
      *error = "身份路径为空";
    }
    return Status::InvalidArgument;
  }
  const std::string pfx_path = StoredIdentityPfxPath(base_path);
  if (::unlink(pfx_path.c_str()) != 0 && errno != ENOENT) {
    if (error != nullptr) {
      *error = "删除身份文件失败：" + pfx_path;
    }
    return Status::IoError;
  }
  return Status::Ok;
}

namespace {

Status DialTlsImpl(const Endpoint& endpoint, std::string_view spki_pin_sha256_hex,
                   std::uint32_t timeout_ms, Socket** out, std::string* negotiated_version,
                   PeerPinSubject pin_subject, std::string* observed_peer_pin,
                   DialFunction dial) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  // 没有 pin 的 TLS 等于「信任任何能出示自签证书的对端」，对信令链路不可接受。
  // 会话 SRP 的 kNone 与信令首次 TOFU 的 kIssuerCAObserved 都要求空 pin；后者仍验证实际 CA 链；
  // 钉身份却给空 pin 与不钉却给 pin 一样，都是自相矛盾的配置。
  const bool pin_required = PeerPinRequiresExpectedValue(pin_subject);
  if (pin_required != !spki_pin_sha256_hex.empty()) {
    return Status::InvalidArgument;
  }
  // 建连与握手共用一个预算：Deadline 必须在 Dial 之前起算，慢的 TCP 建连不该把握手时间
  // 额外续上（NYCD-352 F-05：原来在 Dial 之后才起算，最坏耗时 ≈ 2×timeout_ms）。
  const Deadline deadline = Deadline::AfterMillis(timeout_ms);
  Socket* tcp = nullptr;
  const Status dialed = dial(endpoint, deadline.RemainingMs(), &tcp);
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
  const std::uint32_t handshake_ms = deadline.RemainingMs();
  if (handshake_ms == 0) {
    // 建连已经吃光预算：不再给握手续时间。
    return Status::Timeout;
  }
  const Status handshaked =
      provider->Handshake(tcp, endpoint.host, spki_pin_sha256_hex, pin_subject, handshake_ms);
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
  // 成功路径同样要交出「对端是谁」：tls.hpp 的契约是「成功与失败都写」，而 Windows 侧
  // 早就这么做了（tls_schannel.cpp 的 DialTls）。少了它，TOFU（首次连接记住服务器身份）
  // 只能靠用户手抄指纹。必须在把 provider 交给 TlsSocket 之前读。
  if (observed_peer_pin != nullptr) {
    observed_peer_pin->assign(provider->PeerPin());
  }
  *out = new TlsSocket(std::move(guard), std::move(provider));
  return Status::Ok;
}

}  // namespace

// 建连 + 握手的便捷入口（信令客户端与 relay 用它）。与 Windows 侧同名同语义：
// 失败时 *out 保持 nullptr，错误码区分 PinMismatch / ChainIncomplete / IoError / Timeout。
Status DialTls(const Endpoint& endpoint, std::string_view spki_pin_sha256_hex, std::uint32_t timeout_ms,
               Socket** out, std::string* negotiated_version, PeerPinSubject pin_subject,
               std::string* observed_peer_pin) {
  return DialTlsImpl(endpoint, spki_pin_sha256_hex, timeout_ms, out, negotiated_version,
                     pin_subject, observed_peer_pin, &Dial);
}

Status DialTlsWithDialer(const Endpoint& endpoint, std::string_view spki_pin_sha256_hex,
                         std::uint32_t timeout_ms, Socket** out, std::string* negotiated_version,
                         PeerPinSubject pin_subject, std::string* observed_peer_pin,
                         DialFunction dial) {
  if (dial == nullptr) {
    return Status::InvalidArgument;
  }
  return DialTlsImpl(endpoint, spki_pin_sha256_hex, timeout_ms, out, negotiated_version,
                     pin_subject, observed_peer_pin, dial);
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
