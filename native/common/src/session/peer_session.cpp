#include "nycdesk/session/peer_session.hpp"

#include <algorithm>
#include <string>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"

namespace nycdesk {
namespace session {
namespace {

std::uint64_t NowMs(Clock& clock) { return clock.NowUs() / 1000u; }

}  // namespace

const char* SessionPhaseName(SessionPhase phase) noexcept {
  switch (phase) {
    case SessionPhase::Idle:
      return "idle";
    case SessionPhase::Negotiating:
      return "negotiating";
    case SessionPhase::Active:
      return "active";
    case SessionPhase::Closed:
      return "closed";
  }
  return "unknown";
}

const char* ReleaseCauseName(ReleaseCause cause) noexcept {
  switch (cause) {
    case ReleaseCause::Bye:
      return "bye";
    case ReleaseCause::ChannelClosed:
      return "channel_closed";
    case ReleaseCause::SilentTimeout:
      return "silent_timeout";
    case ReleaseCause::LocalClose:
      return "local_close";
  }
  return "unknown";
}

PeerSession::PeerSession(transport::Channel& channel, Clock& clock, PeerSessionConfig config)
    : channel_(channel), clock_(clock), config_(std::move(config)) {
  if (config_.auto_active) {
    phase_ = SessionPhase::Active;
  }
}

void PeerSession::ActivateLegacy() {
  if (phase_ == SessionPhase::Closed) {
    return;
  }
  phase_ = SessionPhase::Active;
}

Status PeerSession::Negotiate(const protocol::Hello& peer_hello) {
  if (peer_hello.version != protocol::kProtocolVersion) {
    last_error_code_ = "VERSION_UNSUPPORTED";
    phase_ = SessionPhase::Closed;
    channel_.Close();
    return Status::NotSupported;
  }
  if (!peer_hello.device_id.empty()) {
    remote_holder_ = peer_hello.device_id;
  }
  if (phase_ == SessionPhase::Idle) {
    phase_ = config_.auto_active ? SessionPhase::Active : SessionPhase::Negotiating;
  }
  return Status::Ok;
}

Status PeerSession::Start(const protocol::Start& start) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  roles_ = start.roles;
  active_direction_ = start.active_direction;
  phase_ = SessionPhase::Active;
  if (start_handler_) {
    // 回调在会话线程：与 InputStatsHandler 同一条纪律，回调内不得阻塞。
    try {
      start_handler_(start);
    } catch (...) {
    }
  }
  return Status::Ok;
}

Status PeerSession::Pump() {
  const std::uint64_t now_ms = NowMs(clock_);
  channel_.Tick(now_ms);

  while (true) {
    const Status poll = channel_.PollMessage(&incoming_);
    if (poll == Status::NotFound) {
      break;
    }
    if (!IsOk(poll)) {
      ++dropped_messages_;
      break;
    }
    HandlePacket(incoming_, now_ms);
  }

  if (channel_.state() == transport::ChannelState::Closed && !local_closed_) {
    FireBoth(ReleaseCause::ChannelClosed, now_ms);
  }

  if (phase_ == SessionPhase::Active) {
    for (const auto& item : last_rx_ms_) {
      if (now_ms >= item.second && now_ms - item.second >= config_.silent_release_ms) {
        Fire(item.first, ReleaseCause::SilentTimeout, now_ms);
      }
    }
  }
  return Status::Ok;
}

Status PeerSession::SendInput(const protocol::Input& input) {
  if (phase_ != SessionPhase::Active) {
    return Status::InvalidArgument;
  }
  const std::string direction = OutboundInputDirection();
  if (grant_.Accept(direction, config_.local_holder, NowMs(clock_)) != GrantOutcome::Ok) {
    return Status::Busy;
  }
  const std::string body = protocol::EncodeInput(input);
  return channel_.SendMessage(
      MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
}

Status PeerSession::SendBye(const protocol::Bye& bye) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeBye(bye);
  return channel_.SendMessage(
      MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
}

bool PeerSession::TakeFrame(const std::string& direction, std::vector<std::uint8_t>* assembled,
                            protocol::MediaHeader* header) {
  auto& queue = pending_[direction];
  if (!queue.empty()) {
    *assembled = std::move(queue.front().bytes);
    *header = queue.front().header;
    queue.pop_front();
    return true;
  }
  const auto item = receivers_.find(direction);
  if (item == receivers_.end()) {
    return false;
  }
  return item->second->TakeFrame(assembled, header);
}

const media::VideoRecvStats* PeerSession::MediaStats(const std::string& direction) const {
  const auto item = receivers_.find(direction);
  return item == receivers_.end() ? nullptr : &item->second->stats();
}

void PeerSession::Close() {
  if (local_closed_) {
    return;
  }
  local_closed_ = true;
  FireBoth(ReleaseCause::LocalClose, NowMs(clock_));
  phase_ = SessionPhase::Closed;
  channel_.Close();
}

bool PeerSession::IsMedia(std::size_t size) const {
  if (size == 0) {
    return false;
  }
  return media::LooksLikeMediaPacket(MakeSpan(incoming_.data(), size));
}

void PeerSession::HandlePacket(const std::vector<std::uint8_t>& packet, std::uint64_t now_ms) {
  if (IsMedia(packet.size())) {
    protocol::MediaHeader header;
    if (!protocol::UnpackMediaHeader(packet.data(), packet.size(), &header)) {
      ++dropped_messages_;
      return;
    }
    const std::string direction = DirectionForStream(header.stream_id);
    media::VideoReceiver* receiver = ReceiverFor(direction);
    if (!IsOk(receiver->Push(MakeSpan(packet.data(), packet.size())))) {
      ++dropped_messages_;
    }
    // 立刻把已完成的帧搬出 ready 槽：一次 Pump 内可能连收多帧。
    auto& queue = pending_[direction];
    for (;;) {
      PendingFrame frame;
      if (!receiver->TakeFrame(&frame.bytes, &frame.header)) {
        break;
      }
      queue.push_back(std::move(frame));
    }
    Touch(direction, now_ms);
    return;
  }
  HandleJson(std::string_view(reinterpret_cast<const char*>(packet.data()), packet.size()), now_ms);
}

void PeerSession::HandleJson(std::string_view body, std::uint64_t now_ms) {
  json::Value root;
  if (!IsOk(json::Parse(body, &root)) || !root.IsObject()) {
    ++dropped_messages_;
    return;
  }

  if (root.Find("kind") != nullptr) {
    protocol::Input input;
    if (protocol::DecodeInput(body, &input)) {
      HandleInput(input, now_ms);
    } else {
      ++dropped_messages_;
    }
    return;
  }
  // session.text（id=12）：文本注入。判别用 "text" 字段——它与 Input 的 "kind"
  // 判别键不相交，也不与 Grant 的 "grant_id"、Hello 的 "version"、Start 的
  // "session_id" 冲突，因此可以安全地插在既有分支之间。
  if (root.Find("text") != nullptr) {
    protocol::Text text;
    if (!protocol::DecodeText(body, &text)) {
      ++dropped_messages_;
      return;
    }
    HandleText(text, now_ms);
    return;
  }
  // session.input_stats（id=13）：注入统计。判别走 protocol::IsInputStatsJson——
  // 与 CLI 的回显通道同一份实现，理由见 protocol_dispatch.hpp 的文件注释。
  //
  // 为什么这条分支必须有：它的唯一设计目的就是让**主控端**看见「被系统拦了」，
  // 而主控端走的是 PeerSession；不认它，这条通道就只剩 CLI 的 stdout 一条消费者，
  // 落进下面的兜底分支还会被计成 dropped——把「通道正常工作」记成「丢了一条消息」。
  //
  // 为什么不走租约门控：统计是只读诊断，不产生任何注入动作，用租约拦它只会
  // 让「没有注入权的一方」看不到自己被拦了多少次。
  if (protocol::IsInputStatsJson(root)) {
    protocol::InputStats stats{};
    if (!protocol::DecodeInputStats(body, &stats)) {
      ++dropped_messages_;
      return;
    }
    if (input_stats_handler_) {
      input_stats_handler_(stats);
    }
    return;
  }
  // session.input_ack（id=14）：被控端按采样回推的 seq。判别走 protocol::IsInputAckJson
  // （专有键 host_recv_us），理由见该函数注释：只看 seq 会把握手回显当成 ack。
  if (protocol::IsInputAckJson(root)) {
    protocol::InputAck ack{};
    if (!protocol::DecodeInputAck(body, &ack)) {
      ++dropped_messages_;
      return;
    }
    if (input_ack_handler_) {
      input_ack_handler_(ack);
    }
    return;
  }
  if (root.Find("grant_id") != nullptr) {
    protocol::Grant lease;
    if (!protocol::DecodeGrant(body, &lease)) {
      ++dropped_messages_;
      return;
    }
    if (lease.revoked) {
      grant_.Revoke(lease.grant_id, now_ms);
    } else {
      grant_.Grant(lease, now_ms);
    }
    if (!lease.direction_hint.empty()) {
      Touch(lease.direction_hint, now_ms);
    }
    return;
  }
  if (root.Find("version") != nullptr && root.Find("platform") != nullptr) {
    protocol::Hello hello;
    if (protocol::DecodeHello(body, &hello)) {
      Negotiate(hello);
    } else {
      ++dropped_messages_;
    }
    return;
  }
  if (root.Find("session_id") != nullptr && root.Find("role") != nullptr) {
    protocol::Start start;
    if (protocol::DecodeStart(body, &start)) {
      Start(start);
    } else {
      ++dropped_messages_;
    }
    return;
  }
  if (root.Find("code") != nullptr || root.Find("reason") != nullptr) {
    protocol::Bye bye;
    protocol::DecodeBye(body, &bye);  // 字段全可选，解码失败也按 bye 处理
    peer_bye_ = true;
    phase_ = SessionPhase::Closed;
    FireBoth(ReleaseCause::Bye, now_ms);
    return;
  }
  ++dropped_messages_;
}

void PeerSession::HandleInput(const protocol::Input& input, std::uint64_t now_ms) {
  const std::string direction =
      input.direction_hint.empty() ? InboundInputDirection() : input.direction_hint;
  Touch(direction, now_ms);
  if (config_.grant_required &&
      grant_.Accept(direction, std::string(), now_ms) != GrantOutcome::Ok) {
    ++input_denied_;
    return;
  }
  ++input_applied_;
  if (input_handler_) {
    input_handler_(input, direction);
  }
}

void PeerSession::HandleText(const protocol::Text& text, std::uint64_t now_ms) {
  // 方向与租约判定复用 InboundInputDirection：文本注入在语义上就是输入的一种，
  // 给它单独开一条免租约通道等于绕过「任一时刻只有一个注入者」的约束。
  const std::string direction = InboundInputDirection();
  Touch(direction, now_ms);
  if (config_.grant_required &&
      grant_.Accept(direction, std::string(), now_ms) != GrantOutcome::Ok) {
    ++input_denied_;
    return;
  }
  if (text_handler_) {
    text_handler_(text, direction);
  }
}

void PeerSession::Fire(const std::string& direction, ReleaseCause cause, std::uint64_t now_ms) {
  const std::string key = direction + "|" + ReleaseCauseName(cause);
  if (!fired_.insert(key).second) {
    return;
  }
  ReleaseEvent event{direction, cause, now_ms};
  releases_.push_back(event);
  if (release_handler_) {
    release_handler_(event);
  }
}

void PeerSession::FireBoth(ReleaseCause cause, std::uint64_t now_ms) {
  Fire(kDirectionHostToClient, cause, now_ms);
  Fire(kDirectionClientToHost, cause, now_ms);
}

void PeerSession::Touch(const std::string& direction, std::uint64_t now_ms) {
  last_rx_ms_[direction] = now_ms;
}

std::string PeerSession::DirectionForStream(std::uint8_t stream_id) const {
  if (stream_id == 0 || stream_id == 1) {
    return kDirectionHostToClient;
  }
  if (stream_id == 2) {
    return kDirectionClientToHost;
  }
  return "stream_" + std::to_string(static_cast<unsigned>(stream_id));
}

std::string PeerSession::InboundInputDirection() const {
  return config_.local_role == protocol::Role::Host ? kDirectionClientToHost
                                                    : kDirectionHostToClient;
}

std::string PeerSession::OutboundInputDirection() const {
  return config_.local_role == protocol::Role::Host ? kDirectionHostToClient
                                                    : kDirectionClientToHost;
}

media::VideoReceiver* PeerSession::ReceiverFor(const std::string& direction) {
  auto& slot = receivers_[direction];
  if (!slot) {
    slot = std::make_unique<media::VideoReceiver>();
  }
  return slot.get();
}

}  // namespace session
}  // namespace nycdesk
