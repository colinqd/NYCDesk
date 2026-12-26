// TLS 传输的**稳定契约**：握手、加密流、协商版本、对端身份（SPKI pin）。
//
// 与 net.hpp 同一条分层纪律：接口在 common、实现在平台。
// 会话层只通过 `TlsSocket`（它本身是 Socket）使用 TLS，因此 Linux/Android 换
// Schannel/OpenSSL 实现时，上层一行都不用改。
//
// 身份纪律（D-052 / R-10）：
//   * pin 校验发生在**握手内部**（`TlsProvider::Handshake`）——pin 不符必须握手失败，
//     不允许"先建连成功、再由调用方比较"，否则调用方漏检一次就是明文级风险；
//   * 钉身份时 `expected_spki_pin_sha256_hex` 必须是 64 位十六进制（SPKI DER 的 SHA-256）。
//     空 pin 由实现拒绝（InvalidArgument），不存在"传空串就关掉校验"的开关。
//
// 固定对象的三种验证口径与一种 TOFU 观察口径（D-053 + 信任引导 §P1），由调用方**显式**选，没有默认值可以蒙混：
//   * `kIssuerCA`：信令服务器。链是「离线根 → 中间 CA → 叶子」，钉中间 CA。
//     叶子每 90 天换新私钥，客户端配置零动作；叶子私钥泄露时 pin 仍然有效。
//     对端**必须**把中间 CA 随叶子发出来，否则返回 ChainIncomplete（不退化成钉叶子）。
//   * `kLeaf`：会话通道。被控端的身份是进程内一次性自签证书，没有链可钉。
//   * `kNone`：会话通道、且用户没填会话 pin（方案 §P1：pin 降为可选）。身份改由会话层
//     SRP-6a + 配对码承担；这一层照样取叶子 SPKI（审计与「对方是谁」要用），只是不比对。
//   * `kIssuerCAObserved`：只用于信令服务器首次 TOFU 探测。验证叶子确由随链发送的中间 CA
//     签发，然后返回该中间 CA 的 SPKI；不比较预期 pin，由 UI 展示给用户确认后保存。
//     正式连接仍必须用 `kIssuerCA` 对同一份 SPKI 严格比较。两种观察模式都必须配空 pin。
//
// 版本纪律（D-026/D-027，NYCD-427）：TLS 1.3 优先（Win11 build >= 22000）；
// Win10 及更早走 1.2-legacy（强套件 + pin）；Win11 上 1.3 握手失败时由 DialTls
// 换新 TCP 用 1.2-legacy 重试一次；禁止明文。
// `NegotiatedVersion()` 返回 "1.3" / "1.2-legacy" 供日志留证。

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

// 握手完成后的**加密流**：两端（客户端 provider / 服务端 provider）共用这一组语义，
// 因此只需要一个 Socket 适配器（TlsSocket）。拆出来的理由不是"对称好看"，而是
// 服务端握手由 AcceptSecurityContext 驱动、客户端由 InitializeSecurityContext 驱动，
// 两者除了握手这一件事以外**逐字节相同**（记录层、deadline、缓冲区），
// 抄第二份只会让分片/EXTRA 这类细节在两边慢慢长歪。
class TlsStream {
 public:
  virtual ~TlsStream() = default;

  // 与 Socket 同语义：Write 全量或错误；Read 可能只给 1 字节；
  // 超时返回 Timeout（正常空轮询），链路断开返回 IoError。
  virtual Status Write(ByteSpan data) = 0;
  // 写**这一拍能写的那一部分**并报告写了几字节（与 Socket::SendSome 同一条契约，
  // 理由见 net.hpp 头部第 2 条）。*written > 0 的明文字节已经归本层持有
  // （记录加密完成，最多一条待发），后续由本层按序写出，调用方不许重发。
  virtual Status WriteSome(ByteSpan data, std::size_t* written) = 0;
  virtual Status Read(void* out, std::size_t cap, std::size_t* got) = 0;
  virtual Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) = 0;

  // 握手成功后的实际协商版本（"1.3" / "1.2-legacy"）；未握手返回空串。
  virtual std::string_view NegotiatedVersion() const = 0;
  // 对端**被校验的那个身份**的 SPKI SHA-256（64 位小写 hex）；未握手/取不到返回空串。
  // pin 对象是叶子时就是叶子，是中间 CA 时就是中间 CA —— 与配置里那条 pin 同口径，
  // 这样"日志里的 pin"与"endpoint.json 里的 pin"可以直接一字比对。
  // 它既是审计字段，也是 TOFU（首次信任）落盘的输入。
  //
  // **校验失败时也保留**最后观察到的那个指纹（直到 Close）：错的 pin 唯一的处置办法是
  // 把配置改成"对方实际是谁"，而这句话只有拿到实际指纹才说得出来。失败路径的读取见
  // `transport::DialTls` 的 observed_peer_pin 出参。
  virtual std::string_view PeerPin() const = 0;

  virtual void Close() = 0;
};

// 身份口径：正式信任叶子/中间 CA，或显式只观察身份（SRP / 首次信令 TOFU）。
enum class PeerPinSubject {
  kLeaf,
  kIssuerCA,
  kNone,
  kIssuerCAObserved,
};

// 哪些模式要求调用方提供预期 pin。观察模式必须传空 pin。
constexpr bool PeerPinRequiresExpectedValue(PeerPinSubject subject) noexcept {
  return subject == PeerPinSubject::kLeaf || subject == PeerPinSubject::kIssuerCA;
}

// 哪些模式要从证书链找出真正签发叶子的中间 CA。
constexpr bool PeerPinUsesIssuerCA(PeerPinSubject subject) noexcept {
  return subject == PeerPinSubject::kIssuerCA || subject == PeerPinSubject::kIssuerCAObserved;
}

class TlsProvider : public TlsStream {
 public:
  // 在已建立的 TCP 流上完成握手，并在此处完成身份校验。
  // timeout_ms 是 TCP 之后握手阶段的**总预算**（调用方通常把建连与握手共用一个预算）。
  // 失败时不得留下可读写的流状态：Read/Write 返回 IoError。
  virtual Status Handshake(Socket* tcp, const char* target_name, std::string_view expected_spki_pin_sha256_hex,
                           PeerPinSubject pin_subject, std::uint32_t timeout_ms) = 0;

  // 释放安全上下文与凭据（不关闭底层 TCP：所有权在 TlsSocket）。
  // TlsStream::Close 是同一个动作，这里显式保留同名入口，避免调用方为"关流"分两种写法。
  void Close() override = 0;
};

// 服务端 provider：握手由 AcceptSecurityContext 驱动。
//
// 它**不**继承 TlsStream：服务端没有"先建流再握手"这回事 —— 握手完成后才有可用的加密流，
// 所以这里把流当返回值交出来（客户端相反：provider 本身既是握手器又是流）。
// 这样两边都不需要菱形继承，也不需要在接口里塞 `bool is_server`。
//
// 没有 target_name/期望版本参数：服务端不"连谁"，版本由自己提供的协议集决定；
// 对端身份只可能是 pin（自签场景没有可信 CA 链，域名校验无从谈起）。
// 若身份对象要求双向认证，**校验也在 HandshakeServer 内部完成** —— 与客户端同一纪律：
// 不允许"握手成功、再比 pin"，否则调用方漏检一次就是无身份链路。
class TlsServerProvider {
 public:
  virtual ~TlsServerProvider() = default;

  // 在已 Accept 的 TCP 上完成服务端握手；成功时把加密流的所有权交给 *out。
  // 失败时 *out 保持 nullptr，调用方负责关闭 tcp。
  virtual Status HandshakeServer(Socket* tcp, std::uint32_t timeout_ms, TlsStream** out) = 0;
};

// 服务端身份的**选型**（本文件只声明，实现见平台层）：
//   * pfx_path 非空：从 PKCS#12 读证书+私钥（devcert 的产物，或运维签发的服务端身份）。
//     这是唯一面向部署的路径 —— 私钥不写进仓库，也不由本进程生成。
//   * stored_identity_path 非空：**持久**自签身份（NYCD-171）。首次启动生成密钥与自签证书
//     并落盘，之后每次启动复用同一份，pin 因此跨重启不变 —— 主控端的 TOFU 判据才可能成立。
//     文件不自洽（缺失一半/损坏/口令不匹配）时**失败**，绝不静默重建：静默重建等于悄悄换身份，
//     主控端会把它判成攻击。
//   * 两个都为空：进程内一次性自签（开发/自动化）。每次启动换 pin，不能用来连真机。
struct TlsServerIdentityOptions {
  std::string pfx_path;
  std::string pfx_password;
  // 非空 = 要求客户端出示证书，并在握手内部校验其 SPKI pin（双向认证）。
  // 空 = 只保护服务端身份（客户端身份由会话层 SRP 配对负责）。
  std::string require_client_pin_sha256_hex;
  // 持久身份的**基础路径**（不含扩展名）。两个平台都是同一个 `<path>.pfx`（PKCS#12，
  // 证书+私钥同文件，不依赖 CNG 密钥容器）：一份身份文件、一套导出/导入路径，
  // 主控端在两个平台上看到的是同一种身份载体。
  // 证书主体是固定安装标识，不含端口/信令地址：换端口不该换身份。
  // pfx_path 非空时忽略本字段（部署身份优先）。
  std::string stored_identity_path;
};

// 持久身份的落盘回执（可选出参）：宿主据此区分「首次生成」与「复用」，
// 并把迁移提示说清楚 —— 升级后的第一次启动必然换 pin，用户需要重新确认一次指纹。
struct TlsServerIdentityInfo {
  bool created_first_time{false};
  // 实际写盘的证书文件；空 = 一次性身份，没有落盘。
  std::string identity_file;
  // 失败时的人读原因（不含密钥材料）；成功时为空。
  std::string error;
};

// 服务端身份：证书/凭据只建一次，供每条连接派生 provider。
//
// 为什么不是一个全局函数"当场建 provider"：开发口径的自签证书是**每次生成都不同**的，
// 若每条连接各生成一份，宿主导出的 pin 在第二条连接上就失效了（pin 是身份，不是配置）。
class TlsServerIdentity {
 public:
  virtual ~TlsServerIdentity() = default;

  // 本端叶子证书 SPKI 的 SHA-256（64 位小写 hex）：客户端 `--peer-tls-pin` 填的就是它。
  virtual std::string_view SpkiPin() const = 0;

  // 每条连接一个 provider（安全上下文不能复用）。
  virtual Status MakeProvider(TlsServerProvider** out) = 0;
};

// 平台工厂：Windows 返回 Schannel 实现。失败时 out 保持未写。
// info 可空：给了就填「首次生成 / 落盘文件 / 失败原因」，宿主据此打印迁移提示与处置建议。
Status CreateTlsServerIdentity(const TlsServerIdentityOptions& options, TlsServerIdentity** out,
                               TlsServerIdentityInfo* info = nullptr);

// 删除持久身份（`--reset-tls-identity` 的唯一落点）：证书/私钥文件与平台密钥容器一起删。
// 只删 base_path 派生的东西，不做"删完顺手重建"——下一次正常启动才会生成新身份，
// 于是"重置"这个动作永远只有一种结果（旧身份没了），不会留下半新半旧的状态。
// 幂等：本来就没有身份时返回 Ok（清理没有失败）。
Status DeleteStoredTlsIdentity(const std::string& base_path, std::string* error);

// 客户端工厂：Windows 返回 Schannel 实现；Linux/Android 由 W3 提供各自实现。
Status CreateTlsProvider(TlsProvider** out);

// 把平台 TLS 实现适配成会话层唯一认识的 Socket。
//
// 线程模型与底层 Socket 一致：Send 可从任意线程调用；Recv/Close 由所有者线程调用。
class TlsSocket final : public Socket {
 public:
  // 服务端路径：握手已经在 AcceptSession 里完成，交进来的就是一条可用的加密流。
  TlsSocket(std::unique_ptr<Socket> tcp, std::unique_ptr<TlsStream> stream)
      : tcp_(std::move(tcp)), stream_(stream.release()) {}

  // 客户端路径：provider 既是握手器又是流，这里多记一个 client 视图（非拥有），
  // 否则 Handshake 无从调用 —— TlsStream 上没有握手入口。
  TlsSocket(std::unique_ptr<Socket> tcp, std::unique_ptr<TlsProvider> provider)
      : tcp_(std::move(tcp)), stream_(provider.release()), client_(static_cast<TlsProvider*>(stream_)) {}

  // 只允许调用一次；成功后 Send/Recv 才可用。服务端由 AcceptTlsSocket 在构造前握手。
  // pin_subject 默认 kLeaf，是为了让"会话通道"这类只有叶子的调用点不必重复写；
  // **信令客户端必须显式传 kIssuerCA**（漏写会静默退回钉叶子，正是本设计要消灭的状态）。
  Status Handshake(const char* target_name, std::string_view expected_spki_pin_sha256_hex, std::uint32_t timeout_ms,
                   PeerPinSubject pin_subject = PeerPinSubject::kLeaf) {
    if (tcp_ == nullptr || client_ == nullptr) {
      return Status::Internal;
    }
    return client_->Handshake(tcp_.get(), target_name, expected_spki_pin_sha256_hex, pin_subject, timeout_ms);
  }

  Status Send(ByteSpan data) override {
    return stream_ == nullptr ? Status::IoError : stream_->Write(data);
  }

  // 会话热循环走这一条：写一部分就返回，剩下的留在加密流的出站缓冲里（见 TlsStream::WriteSome）。
  Status SendSome(ByteSpan data, std::size_t* sent) override {
    if (sent == nullptr) {
      return Status::InvalidArgument;
    }
    *sent = 0;
    return stream_ == nullptr ? Status::IoError : stream_->WriteSome(data, sent);
  }

  Status Recv(void* out, std::size_t cap, std::size_t* got) override {
    if (got == nullptr) {
      return Status::InvalidArgument;
    }
    *got = 0;
    return stream_ == nullptr ? Status::IoError : stream_->Read(out, cap, got);
  }

  Status SetTimeout(std::uint32_t recv_ms, std::uint32_t send_ms) override {
    return stream_ == nullptr ? Status::IoError : stream_->SetTimeout(recv_ms, send_ms);
  }

  Status SetNoDelay(bool enabled) override {
    return tcp_ == nullptr ? Status::IoError : tcp_->SetNoDelay(enabled);
  }

  Status SetKeepAlive(bool enabled) override {
    return tcp_ == nullptr ? Status::IoError : tcp_->SetKeepAlive(enabled);
  }

  void Close() override {
    if (stream_ != nullptr) {
      stream_->Close();
      delete stream_;
      stream_ = nullptr;
      client_ = nullptr;
    }
    if (tcp_ != nullptr) {
      tcp_->Close();
      tcp_.reset();
    }
  }

  std::string_view negotiated_version() const {
    return stream_ == nullptr ? std::string_view() : stream_->NegotiatedVersion();
  }

  std::string_view peer_pin() const {
    return stream_ == nullptr ? std::string_view() : stream_->PeerPin();
  }

 private:
  // 声明顺序即析构顺序的逆序：stream_ 先析构（释放安全上下文），tcp_ 后析构。
  std::unique_ptr<Socket> tcp_;
  TlsStream* stream_{nullptr};   // 拥有；持有裸指针是为了能同时记一个客户端视图
  TlsProvider* client_{nullptr};  // 非拥有；仅客户端路径非空
};

}  // namespace transport
}  // namespace nycdesk

#endif  // NYCDESK_TRANSPORT_TLS_PROVIDER_HPP_
