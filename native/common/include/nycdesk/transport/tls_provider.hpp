// TLS 传输的**稳定契约**：握手、加密流、协商版本、对端身份（SPKI pin）。
//
// 与 net.hpp 同一条分层纪律：接口在 common、实现在平台。
// 会话层只通过 `TlsSocket`（它本身是 Socket）使用 TLS，因此 Linux/Android 换
// Schannel/OpenSSL 实现时，上层一行都不用改。
//
// 身份纪律（D-052 / R-10）：
//   * pin 校验发生在**握手内部**（`TlsProvider::Handshake`）——pin 不符必须握手失败，
//     不允许"先建连成功、再由调用方比较"，否则调用方漏检一次就是明文级风险；
//   * `expected_spki_pin_sha256_hex` 必须是 64 位十六进制（SPKI DER 的 SHA-256）。
//     空 pin 由实现拒绝（InvalidArgument），不存在"关掉校验"的开关。
//
// 版本纪律（D-026/D-027）：TLS 1.3 优先；仅当本机 Schannel 无 1.3 时回退
// 1.2-legacy；禁止明文。`NegotiatedVersion()` 返回 "1.3" / "1.2-legacy" 供日志留证。

#ifndef NYCDESK_TRANSPORT_TLS_PROVIDER_HPP_
#define NYCDESK_TRANSPORT_TLS_PROVIDER_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "nycdesk/common/status.hpp"
#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace transport {

class TlsProvider {
 public:
  virtual ~TlsProvider() = default;

  // 在已建立的 TCP 流上完成握手，并在此处完成身份校验。
  // timeout_ms 是 TCP 之后握手阶段的**总预算**（调用方通常把建连与握手共用一个预算）。
  // 失败时不得留下可读写的流状态：Read/Write 返回 IoError。
  virtual Status Handshake(Socket* tcp, const char* target_name,
                           std::string_view expected_spki_pin_sha256_hex, std::uint32_t timeout_ms) = 0;

  // 以下三个与 Socket 同语义：Write 全量或错误；Read 可能只给 1 字节；
  // 超时返回 Timeout（正常空轮询），链路断开返回 IoError。
  virtual Status Write(ByteSpan data) = 0;
  virtual Status Read(void* out, std::size_t cap, std::size_t* got) = 0;
  virtual Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) = 0;

  // 握手成功后的实际协商版本（"1.3" / "1.2-legacy"）；未握手返回空串。
  virtual std::string_view NegotiatedVersion() const = 0;
  // 对端叶子证书 SPKI 的 SHA-256（64 位小写 hex）；未握手/取不到返回空串。
  // 它既是审计字段，也是 TOFU（首次信任）落盘的输入。
  virtual std::string_view PeerPin() const = 0;

  // 释放安全上下文与凭据；不关闭底层 TCP（所有权在 TlsSocket）。
  virtual void Close() = 0;
};

// 平台工厂：Windows 返回 Schannel 实现；Linux/Android 由 W3 提供各自实现。
Status CreateTlsProvider(TlsProvider** out);

// 把平台 TLS 实现适配成会话层唯一认识的 Socket。
//
// 线程模型与底层 Socket 一致：Send 可从任意线程调用；Recv/Close 由所有者线程调用。
class TlsSocket final : public Socket {
 public:
  TlsSocket(std::unique_ptr<Socket> tcp, std::unique_ptr<TlsProvider> provider)
      : tcp_(std::move(tcp)), provider_(std::move(provider)) {}

  // 只允许调用一次；成功后 Send/Recv 才可用。
  Status Handshake(const char* target_name, std::string_view expected_spki_pin_sha256_hex,
                   std::uint32_t timeout_ms) {
    if (tcp_ == nullptr || provider_ == nullptr) {
      return Status::Internal;
    }
    return provider_->Handshake(tcp_.get(), target_name, expected_spki_pin_sha256_hex, timeout_ms);
  }

  Status Send(ByteSpan data) override {
    return provider_ == nullptr ? Status::IoError : provider_->Write(data);
  }

  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    if (got == nullptr) {
      return Status::InvalidArgument;
    }
    *got = 0;
    return provider_ == nullptr ? Status::IoError : provider_->Read(out, cap, got);
  }

  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    return provider_ == nullptr ? Status::IoError : provider_->SetTimeout(recv_ms, send_ms);
  }

  Status SetNoDelay(bool enabled) override {
    return tcp_ == nullptr ? Status::IoError : tcp_->SetNoDelay(enabled);
  }

  Status SetKeepAlive(bool enabled) override {
    return tcp_ == nullptr ? Status::IoError : tcp_->SetKeepAlive(enabled);
  }

  void Close() override {
    if (provider_ != nullptr) {
      provider_->Close();
      provider_.reset();
    }
    if (tcp_ != nullptr) {
      tcp_->Close();
      tcp_.reset();
    }
  }

  std::string_view negotiated_version() const {
    return provider_ == nullptr ? std::string_view() : provider_->NegotiatedVersion();
  }

  std::string_view peer_pin() const {
    return provider_ == nullptr ? std::string_view() : provider_->PeerPin();
  }

 private:
  // 声明顺序即析构顺序的逆序：provider_ 先析构（释放安全上下文），tcp_ 后析构。
  std::unique_ptr<Socket> tcp_;
  std::unique_ptr<TlsProvider> provider_;
};

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_TLS_PROVIDER_HPP_
