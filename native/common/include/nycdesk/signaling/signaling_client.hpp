// 原生信令客户端：把 Go 信令服务（server/signaling）的 register/lookup/connect/
// candidate/ping 五条消息用**同一条 TLS NDJSON 连接**讲完（1.3 优先，旧 Schannel
// 回退 1.2-legacy，见 transport/tls.hpp 与 D-026）。
//
// 分层：
//   - 传输是 transport::Socket（TLS 是平台实现，见 transport/tls.hpp）；
//   - 消息体用 protocol_gen.hpp + protocol_codec_gen.hpp（生成代码，不手写 JSON 字段名）；
//   - 只有 Envelope 这一层（{"id":N,"body":{...}}\n）是本文件自己拼的，
//     因为 Go 端把它放在 app 包里、没有出现在生成定义中。
//
// 头文件只依赖 common，平台无关。

#ifndef NYCDESK_SIGNALING_SIGNALING_CLIENT_HPP_
#define NYCDESK_SIGNALING_SIGNALING_CLIENT_HPP_

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/transport/net.hpp"

namespace nycdesk {
namespace signaling {

struct DialOptions {
  const char* host{nullptr};
  std::uint16_t port{0};
  // 信令服务器**中间 CA** 的 SPKI SHA-256（64 位 hex），即 endpoint.json 里 `pins` 的值。
  // 不是叶子：叶子的 pin 只对切换前的旧客户端有意义，新客户端拿它会得到 TLS_PIN_MISMATCH。
  std::string_view spki_pin_sha256_hex{};
  std::uint32_t timeout_ms{5000};
};

class Client {
 public:
  Client() = default;
  ~Client();
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;

  // TLS（1.3 优先 / 1.2-legacy 回退）+ SPKI pin（对象=中间 CA）建连；失败时不会留下半开 socket。
  // 失败码 PinMismatch = 连到了别的服务端；ChainIncomplete = 服务端没随叶子发中间 CA。
  Status Dial(const DialOptions& options);

  Status Register(const protocol::SignalingRegister& request, protocol::SignalingRegisterReply* reply);
  Status Lookup(const protocol::SignalingLookup& request, protocol::SignalingLookupReply* reply);
  Status Connect(const protocol::SignalingConnect& request, protocol::SignalingConnectReply* reply);
  Status SendCandidate(const protocol::SignalingCandidate& request, protocol::SignalingCandidateReply* reply);
  Status Ping(std::uint64_t nonce, protocol::SignalingPingReply* reply);

  // 最近一次 server_to_client 的 signaling.error（无错误时 code 为空）。
  // 失败原因和"网络断了"是两回事：前者从线上拿到，后者只有 Status。
  const protocol::SignalingError& last_error() const noexcept { return last_error_; }

  void Close();
  bool connected() const noexcept { return socket_ != nullptr; }

  // 最近一次 Dial 的协商版本："1.3" / "1.2-legacy"（未连上时为空）；供启动日志留证。
  const std::string& tls_version() const noexcept { return tls_version_; }

 private:
  // body 为已编码的 JSON 对象文本；reply_id 是调用方期望的回复 id，
  // 收到 SignalingError 时填 last_error_ 并返回 Status::Internal（错误码在 last_error().code）。
  Status RoundTrip(protocol::MsgID request_id, const std::string& body, protocol::MsgID reply_id,
                   std::string* reply_body);
  Status ReadLine(std::string* line);
  Status WriteAll(std::string_view text);

  std::unique_ptr<transport::Socket> socket_;
  std::string rx_;
  std::string tls_version_;
  protocol::SignalingError last_error_{};
  std::mutex mu_;
};

}  // namespace signaling
}  // namespace nycdesk

#endif  // NYCDESK_SIGNALING_SIGNALING_CLIENT_HPP_
