// 双向对等会话：把「一条通道 + 两套方向」收成一个可测试的状态机。
//
// 边界：
//   * 传输（重连/心跳/定时）在 transport::Channel，本类只调 Tick/PollMessage；
//   * 组帧在 media::VideoReceiver，本类只按 MediaHeader.stream_id 分流；
//   * 注入授权在 session::InputGrant，本类只做门控与审计；
//   * 业务（捕获/编码/解码/注入）通过回调交给 runner。
//
// 兼容模式：既有 host/client runner 与 smoke 脚本不发 hello/start，也不发 Grant。
// 因此 config.auto_active=true 时构造即 Active；config.grant_required=false 时不拦入站 Input。
// 版学校验仍然生效：一旦收到 hello，低版本一律 VERSION_UNSUPPORTED 并关闭通道（修 F-05）。

#ifndef NYCDESK_SESSION_PEER_SESSION_HPP_
#define NYCDESK_SESSION_PEER_SESSION_HPP_

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/video_wire.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/input_grant.hpp"
#include "nycdesk/transport/channel.hpp"

namespace nycdesk {
namespace session {

// 媒体流向（生产者 → 消费者）。stream_id 1/0 归 host_to_client，2 归 client_to_host。
inline constexpr const char* kDirectionHostToClient = "host_to_client";
inline constexpr const char* kDirectionClientToHost = "client_to_host";

enum class SessionPhase : std::uint8_t {
  Idle = 0,
  Negotiating = 1,
  Active = 2,
  Closed = 3,
};

const char* SessionPhaseName(SessionPhase phase) noexcept;

enum class ReleaseCause : std::uint8_t {
  Bye = 0,
  ChannelClosed = 1,
  SilentTimeout = 2,
  LocalClose = 3,
};

const char* ReleaseCauseName(ReleaseCause cause) noexcept;

struct ReleaseEvent {
  std::string direction;
  ReleaseCause cause{ReleaseCause::Bye};
  std::uint64_t at_ms{0};
};

struct PeerSessionConfig {
  protocol::Role local_role{protocol::Role::Host};
  std::string local_holder{"local"};
  bool auto_active{false};
  bool grant_required{false};
  std::uint32_t silent_release_ms{3000};
};

class PeerSession {
 public:
  using InputHandler = std::function<Status(const protocol::Input&, const std::string& direction)>;
  // 文本注入处理器。与 InputHandler 分开声明而不是塞进同一个签名：
  // protocol::Input 与 protocol::Text 是两个独立消息，混成一个 handler 会让
  // 下游被迫用「哪个字段非空」来猜类型——那正是在 schema 之外造第二份协议。
  using TextHandler = std::function<Status(const protocol::Text&, const std::string& direction)>;
  // 注入统计处理器（session.input_stats，id=13）。
  //
  // 与 InputHandler/TextHandler 分开：统计是**只读诊断**，不参与注入、不受租约
  // 门控，签名里也就没有 direction 与 Status（返回失败没有意义——一条统计推不
  // 上去不该反过来打断会话）。
  using InputStatsHandler = std::function<void(const protocol::InputStats&)>;
  // 收到对端 START 时回调（schema_rev 7 起主控端要靠它拿 cursor_baked：被控端采集是否
  // 把光标画进帧，决定锁定态藏不藏本地光标）。为什么不在会话层直接消费：这一层不认识 UI，
  // 只负责把协议事实交出去；缺省不挂 = 老行为。
  using StartHandler = std::function<void(const protocol::Start&)>;
  // 收到被控端 INPUT_ACK 时回调（schema_rev 7 / Q2）：主控端用自己记录的发送时刻
  // 算往返延迟。会话层只负责把协议事件交出去，不持有时钟差、也不认识 UI。
  using InputAckHandler = std::function<void(const protocol::InputAck&)>;
  using ReleaseHandler = std::function<void(const ReleaseEvent&)>;

  PeerSession(transport::Channel& channel, Clock& clock, PeerSessionConfig config);

  PeerSession(const PeerSession&) = delete;
  PeerSession& operator=(const PeerSession&) = delete;

  // hello 版本握手：版本不等于本端 kProtocolVersion → VERSION_UNSUPPORTED + 关通道。
  Status Negotiate(const protocol::Hello& peer_hello);
  // roles / active_direction：记录并进入 Active。
  Status Start(const protocol::Start& start);
  // 兼容既有 runner：跳过 hello/start，直接进入 Active。
  void ActivateLegacy();

  // 推进通道并分派所有待收消息（媒体 + JSON）。拒绝注入不算 fatal，返回 Ok。
  Status Pump();

  Status SendInput(const protocol::Input& input);
  Status SendBye(const protocol::Bye& bye);

  bool TakeFrame(const std::string& direction, std::vector<std::uint8_t>* assembled,
                 protocol::MediaHeader* header);
  const media::VideoRecvStats* MediaStats(const std::string& direction) const;

  InputGrant& grant() noexcept { return grant_; }
  const InputGrant& grant() const noexcept { return grant_; }

  SessionPhase phase() const noexcept { return phase_; }
  const std::string& last_error_code() const noexcept { return last_error_code_; }
  bool peer_bye() const noexcept { return peer_bye_; }
  std::uint64_t input_applied() const noexcept { return input_applied_; }
  std::uint64_t input_denied() const noexcept { return input_denied_; }
  std::uint64_t dropped_messages() const noexcept { return dropped_messages_; }
  const std::vector<ReleaseEvent>& releases() const noexcept { return releases_; }
  const std::vector<std::string>& roles() const noexcept { return roles_; }
  const std::string& active_direction() const noexcept { return active_direction_; }

  void SetInputHandler(InputHandler handler) { input_handler_ = std::move(handler); }
  void SetTextHandler(TextHandler handler) { text_handler_ = std::move(handler); }
  void SetInputStatsHandler(InputStatsHandler handler) {
    input_stats_handler_ = std::move(handler);
  }
  void SetReleaseHandler(ReleaseHandler handler) { release_handler_ = std::move(handler); }
  void SetStartHandler(StartHandler handler) { start_handler_ = std::move(handler); }
  void SetInputAckHandler(InputAckHandler handler) { input_ack_handler_ = std::move(handler); }

  // 幂等：每个方向各发一次 LocalClose，然后关通道。
  void Close();

 private:
  bool IsMedia(std::size_t size) const;
  void HandlePacket(const std::vector<std::uint8_t>& packet, std::uint64_t now_ms);
  void HandleJson(std::string_view body, std::uint64_t now_ms);
  void HandleInput(const protocol::Input& input, std::uint64_t now_ms);
  // session.text 的接收处理。与 HandleInput 共用同一套方向/租约判定：
  // 文本注入和鼠标键盘属于同一类「输入动作」，不能出现「按键要租约、文本不要租约」
  // 的双重标准，否则租约就形同虚设。
  void HandleText(const protocol::Text& text, std::uint64_t now_ms);
  void Fire(const std::string& direction, ReleaseCause cause, std::uint64_t now_ms);
  void FireBoth(ReleaseCause cause, std::uint64_t now_ms);
  void Touch(const std::string& direction, std::uint64_t now_ms);
  std::string DirectionForStream(std::uint8_t stream_id) const;
  std::string InboundInputDirection() const;
  std::string OutboundInputDirection() const;
  media::VideoReceiver* ReceiverFor(const std::string& direction);

  transport::Channel& channel_;
  Clock& clock_;
  PeerSessionConfig config_;
  SessionPhase phase_{SessionPhase::Idle};
  std::string last_error_code_;
  bool peer_bye_{false};
  bool local_closed_{false};
  std::string remote_holder_{"peer"};
  std::vector<std::string> roles_;
  std::string active_direction_;

  InputGrant grant_;
  InputHandler input_handler_;
  TextHandler text_handler_;
  InputStatsHandler input_stats_handler_;
  StartHandler start_handler_;
  InputAckHandler input_ack_handler_;
  ReleaseHandler release_handler_;

  std::vector<std::uint8_t> incoming_;
  std::map<std::string, std::unique_ptr<media::VideoReceiver>> receivers_;
  // VideoReceiver 只保留「最近一帧」的 ready 槽；一次 Pump 可能收多帧，
  // 这里按方向先把已完成的帧搬进队列，避免快消费者场景下帧被下一帧覆盖。
  struct PendingFrame {
    std::vector<std::uint8_t> bytes;
    protocol::MediaHeader header;
  };
  std::map<std::string, std::deque<PendingFrame>> pending_;
  std::map<std::string, std::uint64_t> last_rx_ms_;
  std::set<std::string> fired_;
  std::vector<ReleaseEvent> releases_;

  std::uint64_t input_applied_{0};
  std::uint64_t input_denied_{0};
  std::uint64_t dropped_messages_{0};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_PEER_SESSION_HPP_
