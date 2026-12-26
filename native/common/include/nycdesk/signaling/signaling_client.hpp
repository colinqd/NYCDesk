// 原生信令客户端：把 Go 信令服务（server/signaling）的 register/lookup/connect/
// candidate/ping 五条消息用**同一条 TLS NDJSON 连接**讲完（Win11 走 1.3，Win10 及更早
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

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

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

  // ---- W2.3/W2.4：服务器主动推送 */
  //
  // 中继授权（105）是**推送**语义：服务器把它推给会话两端，而不是回一条 reply。
  // 一请求一回复的读循环无法同时处理"我的回复"和"别人给我的推送"，而且宿主侧还有
  // 心跳线程在同一条连接上发 ping —— 两个读者必然打架。所以这里加一个可选的入站泵：
  // 泵是**唯一的读者**，RPC 改成"写 + 等泵分发回来的回复"。
  //
  // 不调用 StartPushPump 时行为与以前逐字节一致（老脚本/老测试零影响）。
  Status StartPushPump();

  // 申请中继：发出 105（只带 session_id），等服务器推送授权。需要先 StartPushPump。
  //
  // 链路未就绪（没 Dial 过、或重连期间被 Close）返回 Status::Busy = 这一刻问不到，
  // 稍后重试；**不是** InvalidArgument（那是"调用方传了非法参数"，会把一次正常的
  // 断线重连写成调用方的错，见 NYCD-164）。
  Status RequestRelay(const protocol::SignalingRelay& request, protocol::SignalingRelay* grant,
                      std::uint32_t timeout_ms);

  // 只等推送（被控端：服务器在观众申请时把授权推给它）。
  // Timeout = 这一刻没有票；Busy = 链路未就绪（重连中），两者都不是错误。
  Status WaitRelayGrant(protocol::SignalingRelay* grant, std::uint32_t timeout_ms);

  // ---- UDP 打洞撮合（schema_rev 23，NYCD-158）----
  //
  // 提交本端打洞端点并拿回服务器手上现有的对端端点。**不幂等**：重复提交 = 重新打洞，
  // 服务端会覆盖并再次转推（见 registry.SubmitPunch 的注释），所以这条路不能像候选那样去重。
  Status SubmitPunch(const protocol::SignalingPunchOffer& request,
                     protocol::SignalingPunchReply* reply, std::uint32_t timeout_ms);

  // 等**对端**的 punch_offer 转推。被控端用它：它不认识会话，直到有人想打洞才动。
  // Timeout = 这一刻还没有（正常空轮询）；Busy = 信令链路重连中、这一刻问不到，也不是错误。
  Status WaitPunchOffer(protocol::SignalingPunchOffer* offer, std::uint32_t timeout_ms);

  // 最近一次 server_to_client 的 signaling.error（无错误时 code 为空）。
  // 失败原因和"网络断了"是两回事：前者从线上拿到，后者只有 Status。
  const protocol::SignalingError& last_error() const noexcept { return last_error_; }

  void Close();
  bool connected() const noexcept { return socket_ != nullptr; }

  // 最近一次 Dial 的协商版本："1.3" / "1.2-legacy"（未连上时为空）；供启动日志留证。
  const std::string& tls_version() const noexcept { return tls_version_; }

 private:
  // 单测把内存假 socket 装进 Client 以驱动泵/分发路径（tests/native/signaling_client_test.cpp）。
  // 只声明友元，不增加任何运行期入口：Dial 仍然只走真实 TLS。
  friend struct SignalingClientTestAccess;

  // body 为已编码的 JSON 对象文本；reply_id 是调用方期望的回复 id，
  // 收到 SignalingError 时填 last_error_ 并返回 Status::Internal（错误码在 last_error().code）。
  // timeout_ms = 0 用本连接的缺省预算（rpc_timeout_ms_）。
  Status RoundTrip(protocol::MsgID request_id, const std::string& body, protocol::MsgID reply_id,
                   std::string* reply_body, std::uint32_t timeout_ms = 0);
  Status ReadLine(std::string* line);
  Status WriteAll(std::string_view text);

  // 泵线程：唯一的读者。recv 超时是它的轮询节拍，也决定 Close 的最长等待。
  void PumpLoop();
  void Dispatch(std::string_view line);
  bool WaitForReplyLocked(std::unique_lock<std::mutex>& lock, std::uint32_t timeout_ms);

  std::unique_ptr<transport::Socket> socket_;
  std::string rx_;
  std::string tls_version_;
  protocol::SignalingError last_error_{};
  std::mutex mu_;

  // ---- 入站泵与推送队列 ----
  bool pump_active_{false};
  bool pump_stop_{false};
  bool pump_broken_{false};
  std::thread pump_;
  std::condition_variable cv_;
  // 有一次 RPC 在等回复时的期望 id 与结果（锁内读写）。
  bool reply_pending_{false};
  bool reply_ready_{false};
  bool reply_is_error_{false};
  protocol::MsgID reply_id_{protocol::MsgID::SignalingPingReply};
  std::string reply_body_;
  // 请求序号（NYCD-350 F-14）：envelope 带单调 seq，服务端原样回显；回复的 seq 与
  // 本次请求对不上就是前一次超时请求的迟到回复，丢弃继续等。老服务端不回显（seq=0）
  // 时退回按 id 匹配，保持向后兼容。
  std::uint64_t next_request_seq_{1};
  std::uint64_t reply_seq_{0};
  // RequestRelay 在等推送授权时，服务端拒绝会回 SignalingError（RELAY_REQUIRED 等）：
  // 用独立标志唤醒它，而不是复用 reply_pending_（心跳线程的 RoundTrip 可能同时在等）。
  bool relay_pending_{false};
  bool relay_error_{false};
  std::deque<protocol::SignalingRelay> grants_;
  std::deque<protocol::SignalingPunchOffer> punch_offers_;
  std::uint32_t rpc_timeout_ms_{10000};
};

// 建连的「填参 → Dial」这一步：host 与 client 两个壳都要做，各写一份的后果是某处漏填
// timeout 或 pin，而症状只是「偶发连不上」—— 排查方向会先跑到网络去。
inline Status DialSignaling(Client* client, const char* host, std::uint16_t port,
                            std::string_view spki_pin_sha256_hex, std::uint32_t timeout_ms) {
  if (client == nullptr) {
    return Status::InvalidArgument;
  }
  DialOptions options{};
  options.host = host;
  options.port = port;
  options.spki_pin_sha256_hex = spki_pin_sha256_hex;
  options.timeout_ms = timeout_ms;
  return client->Dial(options);
}

}  // namespace signaling
}  // namespace nycdesk

#endif  // NYCDESK_SIGNALING_SIGNALING_CLIENT_HPP_
