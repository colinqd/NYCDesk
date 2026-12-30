#include "nycdesk/session/peer_session.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>

#include "drop_log_keys.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/zeroize.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"

namespace nycdesk {
namespace session {
namespace {

std::uint64_t NowMs(Clock& clock) { return clock.NowUs() / 1000u; }

// session.error 的「致命」判据。
//
// 为什么需要一张白名单，而不是只看 fatal 字段：fatal 是**对端的自述**，老对端/降级实现
// 可能不带它（解码默认 false）。而身份/认证类失败一旦发生，继续会话等于信任一个换了
// 身份或没过认证的端点 —— 这与仓库里那条「安全错误必须在最内层短路，不许被重试/分类
// 洗掉」的纪律是同一条。
//
// 为什么其余错误**不**在名单里：CAPABILITY_UNSUPPORTED / ROLE_CONFLICT /
// VERSION_UNSUPPORTED / RATE_LIMITED 都是**局部**失败（这一条 config 不支持、这一条
// START 冲突、这一条消息不认识、这一条发太快），本端自己的三个产出点也全部标了
// fatal=false。把它们当致命，正是 NYCD-87 那个「一次 session.config 杀掉整条会话」。
bool IsFatalPeerError(const protocol::Error& error) {
  if (error.fatal) {
    return true;
  }
  protocol::ErrorCode code{};
  if (!protocol::ParseErrorCode(error.code, &code)) {
    return false;  // 未知错误码：按可继续处理，不猜严重性
  }
  switch (code) {
    case protocol::ErrorCode::AuthFailed:        // 凭据已被拒：同一会话不可能再通过认证
    case protocol::ErrorCode::IdentityChanged:   // 对端身份变了：继续等于接受换过的端点
    case protocol::ErrorCode::PairCodeInvalid:   // 会话建立的前提（配对码）不成立
    case protocol::ErrorCode::PairCodeExpired:   // 同上，只是原因不同
    case protocol::ErrorCode::PairCodeRequired:  // 对端要求配对码而本端没给
      return true;
    default:
      return false;
  }
}

}  // namespace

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
    case ReleaseCause::PeerError:
      return "peer_error";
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
  if (phase_ == SessionPhase::Idle) {
    phase_ = config_.auto_active ? SessionPhase::Active : SessionPhase::Negotiating;
  }
  return Status::Ok;
}

Status PeerSession::Start(const protocol::Start& start) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  // 生效方向一旦确定，本端的媒体与注入语义就绑在它上面（谁发帧、谁注入）。
  // 第二条 START 把它翻过来意味着双方都以为自己在控制对方：静默接受会让输入在两个
  // 方向之间来回横跳，现象是「有时能点、有时点到对面」。所以拒收这一条并回
  // ROLE_CONFLICT，**会话本身继续**（fatal=false）—— 重连/重协商是正常事件，
  // 不该因为它把整条链路断开。空方向（老对端不发该字段）不参与判定。
  if (!active_direction_.empty() && !start.active_direction.empty() &&
      start.active_direction != active_direction_) {
    (void)SendError(protocol::ErrorCode::RoleConflict,
                    "START active_direction conflicts with the session already active", false);
    return Status::InvalidArgument;
  }
  // 首值生效：空方向（老对端/重发）不能把已绑定的方向抹掉，否则第三条 START 就能翻转
  // 控制方向，双方对「谁发帧、谁注入」的理解会不一致；roles 同理。
  if (active_direction_.empty()) {
    active_direction_ = start.active_direction;
  }
  if (roles_.empty()) {
    roles_ = start.roles;
  }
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

  // 异步解锁的回执：worker 把 ack 放进队列，这里在会话循环里发出去（通道只由本线程写）。
  if (unlock_ack_queue_ != nullptr) {
    std::vector<protocol::UnlockAck> ready;
    {
      std::lock_guard<std::mutex> lock(unlock_ack_queue_->mutex);
      ready.swap(unlock_ack_queue_->acks);
    }
    for (const protocol::UnlockAck& ack : ready) {
      (void)SendUnlockAck(ack);
    }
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

  // 每轮 Pump（= 调用方的每一帧）都把组帧器的重同步请求泵出去。
  // 为什么不留到「上层想起来再查」：调用方一旦忘了查，丢包恢复就整条失效，而症状
  // （花屏永不恢复）出现在很远的地方。放在 Pump 里，凡是驱动会话的地方就都覆盖到了。
  // 只在 Active 时发：Idle/Negotiating 阶段请求关键帧对老对端没有意义，而 Closed 阶段
  // 发不出去只会在日志里刷一行失败。
  if (phase_ == SessionPhase::Active) {
    PumpReceiverKeyframeRequests();
  }
  return Status::Ok;
}

Status PeerSession::SendPayload(ByteSpan payload, transport::SendClass cls) {
  if (send_queue_ != nullptr) {
    return send_queue_->Send(cls, payload);
  }
  return channel_.SendMessage(payload);
}

Status PeerSession::LogSendFailure(const Status& sent, const char* what) {
  if (!IsOk(sent)) {
    std::fprintf(stderr, "peer_session: %s send failed (%s)\n", what, StatusName(sent));
  }
  return sent;
}

Status PeerSession::SendFileList(const protocol::FileList& list) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeFileList(list);
  // Reliable 类而不是 File 类：一条目录应答被晚到几十毫秒只是界面慢一拍，而丢了它就是
  // "点了没反应"（文件块可以重排、目录请求不能靠对端重发来救）。
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "file_list");
}

Status PeerSession::SendFileChannel(const protocol::FileChannel& announce) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeFileChannel(announce);
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "file_channel");
}

Status PeerSession::SendClipboard(const protocol::Clipboard& notice) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeClipboard(notice);
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "clipboard");
}

Status PeerSession::SendClipboardGet(const protocol::ClipboardGet& request) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeClipboardGet(request);
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "clipboard_get");
}

Status PeerSession::SendClipboardData(const protocol::ClipboardData& data) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeClipboardData(data);
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "clipboard_data");
}

Status PeerSession::SendFileGet(const protocol::FileGet& reply) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeFileGet(reply);
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "file_get");
}

Status PeerSession::SendFileMkdir(const protocol::FileMkdir& message) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeFileMkdir(message);
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "file_mkdir");
}

Status PeerSession::SendFileDelete(const protocol::FileDelete& message) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeFileDelete(message);
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "file_delete");
}

Status PeerSession::SendFileMove(const protocol::FileMove& message) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeFileMove(message);
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "file_move");
}

Status PeerSession::SendFileRename(const protocol::FileRename& message) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeFileRename(message);
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "file_rename");
}

Status PeerSession::SendFileStat(const protocol::FileStat& message) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeFileStat(message);
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "file_stat");
}

Status PeerSession::SendFileCopyStart(const protocol::FileCopyStart& message) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeFileCopyStart(message);
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "file_copy_start");
}

Status PeerSession::SendFileCopyProgress(const protocol::FileCopyProgress& progress) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeFileCopyProgress(progress);
  // 进度可以晚到，但不能丢，否则界面会在最后一秒前一直显示 0%。Reliable 类与目录应答
  // 同一条理由：它比文件块轻得多，让路给输入之后再发不迟。
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "file_copy_progress");
}

Status PeerSession::SendFileCopyDone(const protocol::FileCopyDone& done) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeFileCopyDone(done);
  return LogSendFailure(SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()),
                                              body.size())),
                        "file_copy_done");
}

Status PeerSession::SendVideoFeedback(const protocol::VideoFeedback& feedback) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeVideoFeedback(feedback);
  // 反馈发不出去不是会话错误（通道下一刻会自己判死），但必须留一行：否则「自适应
  // 一直不生效」会被当成算法问题去查，而真因是这条上行被堵住了。
  const Status sent = LogSendFailure(
      SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "video_feedback");
  if (!IsOk(sent)) {
    return sent;
  }
  return Status::Ok;
}

Status PeerSession::SendCursor(const protocol::Cursor& cursor) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeCursor(cursor);
  const Status sent = LogSendFailure(
      SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "cursor");
  if (!IsOk(sent)) {
    return sent;
  }
  return Status::Ok;
}

Status PeerSession::SendCursorShape(const protocol::CursorShape& shape) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeCursorShape(shape);
  const Status sent = LogSendFailure(
      SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "cursor_shape");
  if (!IsOk(sent)) {
    return sent;
  }
  return Status::Ok;
}

Status PeerSession::SendCursorShapeRequest(const protocol::CursorShapeRequest& request) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeCursorShapeRequest(request);
  const Status sent = LogSendFailure(
      SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "cursor_shape_request");
  if (!IsOk(sent)) {
    return sent;
  }
  return Status::Ok;
}

// 运行期回退（schema_rev 27，COL-228）：被控端把光标切回烘焙时发一条。为什么不做成
// session.start 的复用：START 带屏表/SRP 证明等一堆字段，用它表达"我改主意了"会让
// 客户端以为换了一条会话（TOFU/能力缓存都可能按 session_id 存），而这条只描述一个开关。
Status PeerSession::SendCursorFallback(const protocol::CursorFallback& fallback) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeCursorFallback(fallback);
  const Status sent = LogSendFailure(
      SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "cursor_fallback");
  if (!IsOk(sent)) {
    return sent;
  }
  return Status::Ok;
}

Status PeerSession::SendViewport(const protocol::Viewport& viewport) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeViewport(viewport);
  const Status sent = LogSendFailure(
      SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "viewport");
  if (!IsOk(sent)) {
    return sent;
  }
  ++viewport_sent_;
  return Status::Ok;
}

Status PeerSession::SendViewportAck(const protocol::ViewportAck& ack) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeViewportAck(ack);
  const Status sent = LogSendFailure(
      SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "viewport_ack");
  if (!IsOk(sent)) {
    return sent;
  }
  ++viewport_acks_sent_;
  return Status::Ok;
}

Status PeerSession::SendStats(const protocol::Stats& stats) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeStats(stats);
  const Status sent = LogSendFailure(
      SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "stats");
  if (!IsOk(sent)) {
    return sent;
  }
  return Status::Ok;
}

Status PeerSession::SendCameraList(const protocol::CameraList& list) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeCameraList(list);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "camera_list");
}

Status PeerSession::SendCameraStart(const protocol::CameraStart& start) {
  if (phase_ != SessionPhase::Active) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeCameraStart(start);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "camera_start");
}

Status PeerSession::SendCameraStop(const protocol::CameraStop& stop) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeCameraStop(stop);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "camera_stop");
}

Status PeerSession::SendCameraState(const protocol::CameraState& state) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeCameraState(state);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "camera_state");
}

Status PeerSession::SendAudioList(const protocol::AudioList& list) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeAudioList(list);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "audio_list");
}

Status PeerSession::SendAudioStart(const protocol::AudioStart& start) {
  if (phase_ != SessionPhase::Active) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeAudioStart(start);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "audio_start");
}

Status PeerSession::SendVideoEnable(const protocol::VideoEnable& request) {
  if (phase_ != SessionPhase::Active) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeVideoEnable(request);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "video_enable");
}

Status PeerSession::SendAudioStop(const protocol::AudioStop& stop) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeAudioStop(stop);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "audio_stop");
}

Status PeerSession::SendAudioState(const protocol::AudioState& state) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeAudioState(state);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "audio_state");
}

Status PeerSession::SendHostAudio(const protocol::HostAudio& request) {
  // 与 audio_start 同一条前置：只有在会话真正 Active 之后才谈得上控制对端设备。
  if (phase_ != SessionPhase::Active) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeHostAudio(request);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "host_audio");
}

Status PeerSession::SendPrivacyScreen(const protocol::PrivacyScreen& request) {
  // 与 host_audio 同一条前置：只有在会话真正 Active 之后才谈得上控制对端屏幕。
  if (phase_ != SessionPhase::Active) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodePrivacyScreen(request);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "privacy_screen");
}

Status PeerSession::SendLockScreen(const protocol::LockScreen& request) {
  // 与 privacy_screen 同一条前置：只有在会话真正 Active 之后才谈得上控制对端会话。
  if (phase_ != SessionPhase::Active) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeLockScreen(request);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "lock_screen");
}

Status PeerSession::SendUnlock(const protocol::Unlock& request) {
  // 与 lock_screen 同一条前置：控制请求只在会话真正 Active 之后才发得出去。
  if (phase_ != SessionPhase::Active) {
    return Status::InvalidArgument;
  }
  // 口令在 wire body 里还有一份：用作用域守卫擦掉，成功/失败/异常都不留明文。
  // 走 channel_.SendSensitiveMessage 且绕过 SendPayload/SendQueue：SendQueue 会把 payload
  // 复制进队列节点且析构不擦；SendSensitiveMessage 则保证通道发送缓冲里的副本在交出后
  // 立刻清零，Close/断链/析构时也清零未写出的残留（unlock 是低频小消息，直发可接受）。
  struct WireWipe {
    std::string* body;
    ~WireWipe() {
      if (body != nullptr && !body->empty()) {
        SecureZero(body->data(), body->size());
      }
    }
  };
  std::string body = protocol::EncodeUnlock(request);
  WireWipe wipe{&body};
  return LogSendFailure(
      channel_.SendSensitiveMessage(
          MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "unlock");
}

Status PeerSession::SendUnlockServiceGet(const protocol::UnlockServiceGet& request) {
  // 与 lock_screen 同一条前置：控制请求只在会话真正 Active 之后才发得出去。
  if (phase_ != SessionPhase::Active) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeUnlockServiceGet(request);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "unlock_service_get");
}

Status PeerSession::SendUnlockServiceSet(const protocol::UnlockServiceSet& request) {
  if (phase_ != SessionPhase::Active) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeUnlockServiceSet(request);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "unlock_service_set");
}

Status PeerSession::SendHostAudioState(const protocol::HostAudioState& state) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeHostAudioState(state);
  return LogSendFailure(
      channel_.SendMessage(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "host_audio_state");
}

void PeerSession::PumpReceiverKeyframeRequests() {
  for (auto& item : receivers_) {
    for (;;) {
      const std::optional<KeyframeRequest> request = item.second->PollKeyframeRequest();
      if (!request.has_value()) {
        break;
      }
      // 组帧器只知道「哪一路的哪一帧把链路弄断了」，reason 是给人看的信息：
      // frame_id 0 = 会话重置（没有具体帧号）→ Recovery；否则是跨帧跳跃 → Gap。
      // stream_id 必须原样带走：摄像头流（1）断了参考链，光给桌面流要 IDR 救不回来。
      const protocol::KeyframeReason reason = request->frame_id == 0
                                                  ? protocol::KeyframeReason::Recovery
                                                  : protocol::KeyframeReason::Gap;
      (void)SendKeyframeRequest(reason, request->frame_id, request->stream_id);
    }
  }
}

Status PeerSession::SendInput(const protocol::Input& input) {
  if (phase_ != SessionPhase::Active) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeInput(input);
  return SendPayload(
      MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
}

Status PeerSession::SendBye(const protocol::Bye& bye) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeBye(bye);
  return SendPayload(
      MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
}

Status PeerSession::SendStart(const protocol::Start& start) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeStart(start);
  return SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
}

Status PeerSession::SendKeyframeRequest(protocol::KeyframeReason reason, std::uint32_t frame_id,
                                        std::uint8_t stream_id) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  protocol::KeyframeRequest request{};
  request.reason = reason;
  request.frame_id = frame_id;
  request.stream_id = stream_id;
  const std::string body = protocol::EncodeKeyframeRequest(request);
  // 发不出去不改会话结果（通道下一刻就会被判死），但必须留一行：静默失败的表现是
  // 「丢包后花屏永不恢复」而日志里一条错都没有。
  const Status sent = LogSendFailure(
      SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size())),
      "keyframe_request");
  if (!IsOk(sent)) {
    return sent;
  }
  ++keyframe_requests_sent_;
  if (keyframe_sent_handler_) {
    try {
      keyframe_sent_handler_(request);
    } catch (...) {
    }
  }
  return Status::Ok;
}

Status PeerSession::SendLockScreenAck(const protocol::LockScreenAck& ack) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeLockScreenAck(ack);
  return SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
}

Status PeerSession::SendPrivacyScreenAck(const protocol::PrivacyScreenAck& ack) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodePrivacyScreenAck(ack);
  return SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
}

Status PeerSession::SendUnlockAck(const protocol::UnlockAck& ack) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeUnlockAck(ack);
  return SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
}

Status PeerSession::SendUnlockServiceState(const protocol::UnlockServiceState& state) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeUnlockServiceState(state);
  return SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
}

Status PeerSession::SendLockState(const protocol::LockState& state) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeLockState(state);
  return SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
}

Status PeerSession::SendLockShareState(const protocol::LockShareState& state) {
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeLockShareState(state);
  return SendPayload(MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
}

Status PeerSession::SendError(protocol::ErrorCode code, std::string_view message, bool fatal) {
  protocol::Error error{};
  error.code = std::string(protocol::ErrorCodeName(code));
  error.message = std::string(message);
  error.fatal = fatal;
  // last_error_code_ 先记：它是本端的事实，与「这条消息有没有写出去」无关
  // （通道已关时对端也读不到了，但本地诊断仍需要知道刚刚发生了什么）。
  last_error_code_ = error.code;
  if (phase_ == SessionPhase::Closed) {
    return Status::InvalidArgument;
  }
  const std::string body = protocol::EncodeError(error);
  const Status sent = SendPayload(
      MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
  if (!IsOk(sent)) {
    std::fprintf(stderr, "peer_session: session.error(%s) send failed (%s)\n", error.code.c_str(),
                 StatusName(sent));
    return sent;
  }
  ++errors_sent_;
  return Status::Ok;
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

std::optional<media::VideoRecvStats> PeerSession::MediaStats(
    const std::string& direction) const {
  const auto item = receivers_.find(direction);
  if (item == receivers_.end()) {
    return std::nullopt;
  }
  return item->second->stats();
}

std::optional<media::VideoRecvStats> PeerSession::MediaStats(const std::string& direction,
                                                             std::uint8_t stream_id) const {
  const auto item = receivers_.find(direction);
  if (item == receivers_.end()) {
    return std::nullopt;
  }
  return item->second->stream_stats(stream_id);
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

void PeerSession::HandlePacket(std::vector<std::uint8_t>& packet, std::uint64_t now_ms) {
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

  // 可视区（schema_rev 22）：两条消息必须**排在最前面**判定。
  //
  // 为什么：viewport_ack 带 `reason`，而末尾的 bye 判据是「有 code 或 reason 键」——
  // 排在后面就会被当成 bye，一次放大手势直接把会话关掉。这与文件头记录的
  // 「keyframe_request vs bye 共用 reason」是同一种病，处理方式也一样：先判、判得严。
  if (protocol::IsViewportJson(root)) {
    protocol::Viewport viewport{};
    if (!protocol::DecodeViewport(body, &viewport)) {
      ++dropped_messages_;
      return;
    }
    ++viewport_received_;
    if (viewport_handler_) {
      try {
        viewport_handler_(viewport);
      } catch (...) {
      }
    }
    return;
  }
  if (protocol::IsViewportAckJson(root)) {
    protocol::ViewportAck ack{};
    if (!protocol::DecodeViewportAck(body, &ack)) {
      ++dropped_messages_;
      return;
    }
    ++viewport_acks_received_;
    if (viewport_ack_handler_) {
      try {
        viewport_ack_handler_(ack);
      } catch (...) {
      }
    }
    return;
  }

  // 运行期回退（schema_rev 27，COL-228）必须排在 bye 之前判：两者都带 reason，
  // 而这条额外要求 baked + timestamp_us（见 IsCursorFallbackJson）。
  if (protocol::IsCursorFallbackJson(root)) {
    protocol::CursorFallback fallback{};
    if (!protocol::DecodeCursorFallback(body, &fallback)) {
      ++dropped_messages_;
      return;
    }
    if (cursor_fallback_handler_) {
      try {
        cursor_fallback_handler_(fallback);
      } catch (...) {
      }
    }
    return;
  }

  // 光标通道（schema_rev 26）：三条消息都必须排在 bye 之前判 —— cursor 带 seq 但不带
  // code/reason（bye 的正面判据本来就不会误吃它），可是**顺序仍是判据的一部分**：
  // cursor 与 cursor_shape_request 共用 shape_id，request 必须排在 cursor 之后判。
  // （IsCursorJson 要求 pts_us，两者互斥，顺序只是双保险）。
  if (protocol::IsCursorShapeJson(root)) {
    protocol::CursorShape shape{};
    if (!protocol::DecodeCursorShape(body, &shape)) {
      ++dropped_messages_;
      return;
    }
    if (cursor_shape_handler_) {
      try {
        cursor_shape_handler_(shape);
      } catch (...) {
      }
    }
    return;
  }
  if (protocol::IsCursorJson(root)) {
    protocol::Cursor cursor{};
    if (!protocol::DecodeCursor(body, &cursor)) {
      ++dropped_messages_;
      return;
    }
    if (cursor_handler_) {
      try {
        cursor_handler_(cursor);
      } catch (...) {
      }
    }
    return;
  }
  if (protocol::IsCursorShapeRequestJson(root)) {
    protocol::CursorShapeRequest request{};
    if (!protocol::DecodeCursorShapeRequest(body, &request)) {
      ++dropped_messages_;
      return;
    }
    if (cursor_shape_request_handler_) {
      try {
        cursor_shape_request_handler_(request);
      } catch (...) {
      }
    }
    return;
  }

  // 独立文件通道的公告（schema_rev 33）：expires_ms 是本族唯一的键（见 protocol.toml 的
  // 判别键表）。它不属于 rev 21 的文件族（没有 transfer_id），所以必须在分类之前单独判。
  if (root.Find("expires_ms") != nullptr) {
    protocol::FileChannel announce{};
    if (!protocol::DecodeFileChannel(body, &announce)) {
      LogDecodeDropped("file_channel", root);
      return;
    }
    if (file_channel_handler_) {
      try {
        file_channel_handler_(announce);
      } catch (...) {
      }
    }
    return;
  }

  // 剪贴板（schema_rev 34）：三条消息都没有 transfer_id，必须在文件族之前单独判
  // （ClassifyFileMessage 的第一句就是"没有 transfer_id 返回 None"）。
  const protocol::ClipboardMessageKind clipboard_kind = protocol::ClassifyClipboardMessage(root);
  if (clipboard_kind != protocol::ClipboardMessageKind::None) {
    switch (clipboard_kind) {
      case protocol::ClipboardMessageKind::Notice: {
        protocol::Clipboard notice{};
        if (!protocol::DecodeClipboard(body, &notice)) {
          LogDecodeDropped("clipboard", root);
          return;
        }
        if (clipboard_handler_) {
          try {
            clipboard_handler_(notice);
          } catch (...) {
          }
        }
        return;
      }
      case protocol::ClipboardMessageKind::Get: {
        protocol::ClipboardGet request{};
        if (!protocol::DecodeClipboardGet(body, &request)) {
          LogDecodeDropped("clipboard_get", root);
          return;
        }
        if (clipboard_get_handler_) {
          try {
            clipboard_get_handler_(request);
          } catch (...) {
          }
        }
        return;
      }
      case protocol::ClipboardMessageKind::Data: {
        protocol::ClipboardData data{};
        if (!protocol::DecodeClipboardData(body, &data)) {
          LogDecodeDropped("clipboard_data", root);
          return;
        }
        if (clipboard_data_handler_) {
          try {
            clipboard_data_handler_(data);
          } catch (...) {
          }
        }
        return;
      }
      case protocol::ClipboardMessageKind::None:
        break;
    }
  }

  // 文件互传（schema_rev 21）：六条消息共用 transfer_id，按 protocol::ClassifyFileMessage
  // 的结构判据分流。放在最前面是因为它们与既有任何消息的键集合都不相交，先判最省。
  const protocol::FileMessageKind file_kind = protocol::ClassifyFileMessage(root);
  if (file_kind != protocol::FileMessageKind::None) {
    switch (file_kind) {
      case protocol::FileMessageKind::Offer: {
        protocol::FileOffer offer{};
        if (!protocol::DecodeFileOffer(body, &offer)) {
          LogDecodeDropped("file_offer", root);
          return;
        }
        if (file_offer_handler_) {
          try {
            file_offer_handler_(offer);
          } catch (...) {
          }
        }
        return;
      }
      case protocol::FileMessageKind::Accept: {
        protocol::FileAccept accept{};
        if (!protocol::DecodeFileAccept(body, &accept)) {
          LogDecodeDropped("file_accept", root);
          return;
        }
        if (file_accept_handler_) {
          try {
            file_accept_handler_(accept);
          } catch (...) {
          }
        }
        return;
      }
      case protocol::FileMessageKind::Reject: {
        protocol::FileReject reject{};
        if (!protocol::DecodeFileReject(body, &reject)) {
          LogDecodeDropped("file_reject", root);
          return;
        }
        if (file_reject_handler_) {
          try {
            file_reject_handler_(reject);
          } catch (...) {
          }
        }
        return;
      }
      case protocol::FileMessageKind::Chunk: {
        protocol::FileChunk chunk{};
        if (!protocol::DecodeFileChunk(body, &chunk)) {
          LogDecodeDropped("file_chunk", root);
          return;
        }
        if (file_chunk_handler_) {
          try {
            file_chunk_handler_(chunk);
          } catch (...) {
          }
        }
        return;
      }
      case protocol::FileMessageKind::Done: {
        protocol::FileDone done{};
        if (!protocol::DecodeFileDone(body, &done)) {
          LogDecodeDropped("file_done", root);
          return;
        }
        if (file_done_handler_) {
          try {
            file_done_handler_(done);
          } catch (...) {
          }
        }
        return;
      }
      case protocol::FileMessageKind::Cancel: {
        protocol::FileCancel cancel{};
        if (!protocol::DecodeFileCancel(body, &cancel)) {
          LogDecodeDropped("file_cancel", root);
          return;
        }
        if (file_cancel_handler_) {
          try {
            file_cancel_handler_(cancel);
          } catch (...) {
          }
        }
        return;
      }
      case protocol::FileMessageKind::None:
        break;
      // schema_rev 33 的三条只属于**文件通道**（另一条连接）。它们出现在会话通道上说明
      // 对端把通道搞混了（或版本偏斜），这里不处理、不回应：会话通道上的文件族仍然只有
      // rev 21 的六条，多一条处理分支就会让"文件字节走哪条连接"变成两处判断。
      case protocol::FileMessageKind::Resume:
      case protocol::FileMessageKind::TaskStatus:
      case protocol::FileMessageKind::TaskControl:
        break;
    }
  }

  // 文件管理器（schema_rev 30，NYCD-234）：file_list（请求/应答共用）与 file_get。
  //
  // 必须排在文件族**之后**：file_get 请求带 offset，而 file_chunk 也带它 —— 先按
  // transfer_id 分流的文件族把 chunk 挡掉，这四类帧才判得干净（见
  // protocol_dispatch.hpp:ClassifyFileBrowseMessage 的顺序说明）。
  //
  // 应答与失败回包在本类里只做"不落到 pending"：宿主从不主动发这两条请求，收到就说明是
  // 对端在回我们的问（老实现根本没有这条路径），丢掉即可。请求则必须回一条应答 ——
  // 请求方在等它，静默丢弃在界面上就是"点了没反应"。
  {
    const protocol::FileBrowseKind browse_kind = protocol::ClassifyFileBrowseMessage(root);
    if (browse_kind == protocol::FileBrowseKind::ListRequest) {
      protocol::FileList request{};
      if (!protocol::DecodeFileList(body, &request)) {
        LogDecodeDropped("file_list", root);
        return;
      }
      ++file_list_requests_handled_;
      protocol::FileList response{};
      response.path = request.path;
      // 应答标志必须由**会话层**置位：处理器只填内容，忘了置 reply 的应答会被对端读成
      // "又来了一次请求"（空目录那种应答尤其难看出来）。
      response.reply = true;
      if (file_list_handler_) {
        try {
          file_list_handler_(request, &response);
        } catch (...) {
          response.entries.clear();
          response.error_code =
              std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileAccessDenied));
          response.message = "file list handler threw";
        }
      } else {
        response.error_code =
            std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileDenied));
        response.message = "this endpoint does not serve the remote file browser";
      }
      // 处理器可能没填 path（错误路径）：应答必须带回 canonical path，否则客户端不知道
      // 这份错误属于哪个目录。用请求里的 path 兜底而不是空串（required 字段不许空）。
      if (response.path.empty()) {
        response.path = request.path;
      }
      (void)SendFileList(response);
      return;
    }
    if (browse_kind == protocol::FileBrowseKind::GetRequest) {
      protocol::FileGet request{};
      if (!protocol::DecodeFileGet(body, &request)) {
        LogDecodeDropped("file_get", root);
        return;
      }
      ++file_get_requests_handled_;
      protocol::FileGet response{};
      response.path = request.path;
      response.reply = true;
      if (file_get_handler_) {
        try {
          file_get_handler_(request, &response);
        } catch (...) {
          response.error_code =
              std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileAccessDenied));
          response.message = "file get handler threw";
        }
      } else {
        response.error_code =
            std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileDenied));
        response.message = "this endpoint does not serve remote downloads";
      }
      // 只在失败时回一条：成功时服务端已经开始推 file_offer，那条就是应答。多回一条空包
      // 会让客户端收到"既没有错误、也没有传输"的第三种状态，而它没有可做的事。
      if (!response.error_code.empty()) {
        if (response.path.empty()) {
          response.path = request.path;
        }
        (void)SendFileGet(response);
      }
      return;
    }
    if (browse_kind == protocol::FileBrowseKind::ListResponse) {
      protocol::FileList response{};
      if (!protocol::DecodeFileList(body, &response)) {
        LogDecodeDropped("file_list_reply", root);
        return;
      }
      if (file_list_response_handler_) {
        try {
          file_list_response_handler_(response);
        } catch (...) {
        }
      }
      return;
    }
    if (browse_kind == protocol::FileBrowseKind::GetFailure) {
      protocol::FileGet failure{};
      if (!protocol::DecodeFileGet(body, &failure)) {
        LogDecodeDropped("file_get_failure", root);
        return;
      }
      if (file_get_response_handler_) {
        try {
          file_get_response_handler_(failure);
        } catch (...) {
        }
      }
      return;
    }
  }

  // 文件管理器的写操作（schema_rev 31，NYCD-264）。必须排在浏览族**之后**：file_rename
  // 也带 path，而浏览族已经先按自己的判别键把写操作排除掉了（见 protocol_dispatch.hpp）。
  // 请求 → 处理器填应答 → 发回；应答 → 只读回调。宿主从不发请求，客户端从不处理请求，
  // 但两条分支都写在会话层，这样 FFI 侧不需要再判一次方向。
  {
    const protocol::FileOpKind op = protocol::ClassifyFileOpMessage(root);
    switch (op) {
      case protocol::FileOpKind::Mkdir: {
        protocol::FileMkdir message{};
        if (!protocol::DecodeFileMkdir(body, &message)) {
          LogDecodeDropped("mkdir", root);
          return;
        }
        if (message.reply) {
          if (file_mkdir_response_handler_) {
            try {
              file_mkdir_response_handler_(message);
            } catch (...) {
            }
          }
          return;
        }
        protocol::FileMkdir response{};
        response.path = message.path;
        response.parents = message.parents;
        response.reply = true;
        if (file_mkdir_handler_) {
          try {
            file_mkdir_handler_(message, &response);
          } catch (...) {
            response.error_code =
                std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileIoError));
            response.message = "file mkdir handler threw";
          }
        } else {
          response.error_code =
              std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileDenied));
          response.message = "this endpoint does not serve remote file operations";
        }
        (void)SendFileMkdir(response);
        return;
      }
      case protocol::FileOpKind::Delete: {
        protocol::FileDelete message{};
        if (!protocol::DecodeFileDelete(body, &message)) {
          LogDecodeDropped("delete", root);
          return;
        }
        if (message.reply) {
          if (file_delete_response_handler_) {
            try {
              file_delete_response_handler_(message);
            } catch (...) {
            }
          }
          return;
        }
        protocol::FileDelete response{};
        response.path = message.path;
        response.recursive = message.recursive;
        response.permanent = true;
        response.reply = true;
        if (file_delete_handler_) {
          try {
            file_delete_handler_(message, &response);
          } catch (...) {
            response.error_code =
                std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileIoError));
            response.message = "file delete handler threw";
          }
        } else {
          response.error_code =
              std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileDenied));
          response.message = "this endpoint does not serve remote file operations";
        }
        (void)SendFileDelete(response);
        return;
      }
      case protocol::FileOpKind::Move: {
        protocol::FileMove message{};
        if (!protocol::DecodeFileMove(body, &message)) {
          LogDecodeDropped("move", root);
          return;
        }
        if (message.reply) {
          if (file_move_response_handler_) {
            try {
              file_move_response_handler_(message);
            } catch (...) {
            }
          }
          return;
        }
        protocol::FileMove response{};
        response.from = message.from;
        response.to = message.to;
        response.reply = true;
        if (file_move_handler_) {
          try {
            file_move_handler_(message, &response);
          } catch (...) {
            response.error_code =
                std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileIoError));
            response.message = "file move handler threw";
          }
        } else {
          response.error_code =
              std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileDenied));
          response.message = "this endpoint does not serve remote file operations";
        }
        (void)SendFileMove(response);
        return;
      }
      case protocol::FileOpKind::Rename: {
        protocol::FileRename message{};
        if (!protocol::DecodeFileRename(body, &message)) {
          LogDecodeDropped("rename", root);
          return;
        }
        if (message.reply) {
          if (file_rename_response_handler_) {
            try {
              file_rename_response_handler_(message);
            } catch (...) {
            }
          }
          return;
        }
        protocol::FileRename response{};
        response.path = message.path;
        response.name = message.name;
        response.reply = true;
        if (file_rename_handler_) {
          try {
            file_rename_handler_(message, &response);
          } catch (...) {
            response.error_code =
                std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileIoError));
            response.message = "file rename handler threw";
          }
        } else {
          response.error_code =
              std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileDenied));
          response.message = "this endpoint does not serve remote file operations";
        }
        (void)SendFileRename(response);
        return;
      }
      case protocol::FileOpKind::Stat: {
        protocol::FileStat message{};
        if (!protocol::DecodeFileStat(body, &message)) {
          LogDecodeDropped("stat", root);
          return;
        }
        if (message.reply) {
          if (file_stat_response_handler_) {
            try {
              file_stat_response_handler_(message);
            } catch (...) {
            }
          }
          return;
        }
        protocol::FileStat response{};
        response.reply = true;
        if (file_stat_handler_) {
          try {
            file_stat_handler_(message, &response);
          } catch (...) {
            response.ok = false;
            response.error_code =
                std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileIoError));
            response.message = "file stat handler threw";
          }
        } else {
          response.ok = false;
          response.error_code =
              std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileDenied));
          response.message = "this endpoint does not serve remote file operations";
        }
        (void)SendFileStat(response);
        return;
      }
      case protocol::FileOpKind::CopyStart: {
        protocol::FileCopyStart message{};
        if (!protocol::DecodeFileCopyStart(body, &message)) {
          LogDecodeDropped("copy_start", root);
          return;
        }
        if (message.reply) {
          if (file_copy_start_response_handler_) {
            try {
              file_copy_start_response_handler_(message);
            } catch (...) {
            }
          }
          return;
        }
        protocol::FileCopyStart response{};
        response.copy_id = message.copy_id;
        response.sources = message.sources;
        response.dest_dir = message.dest_dir;
        response.recursive = message.recursive;
        response.conflict = message.conflict;
        response.reply = true;
        if (file_copy_start_handler_) {
          try {
            file_copy_start_handler_(message, &response);
          } catch (...) {
            response.ok = false;
            response.error_code =
                std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileIoError));
            response.message = "file copy handler threw";
          }
        } else {
          response.ok = false;
          response.error_code =
              std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileDenied));
          response.message = "this endpoint does not serve remote file operations";
        }
        (void)SendFileCopyStart(response);
        return;
      }
      case protocol::FileOpKind::CopyProgress: {
        protocol::FileCopyProgress progress{};
        if (!protocol::DecodeFileCopyProgress(body, &progress)) {
          LogDecodeDropped("copy_progress", root);
          return;
        }
        if (file_copy_progress_handler_) {
          try {
            file_copy_progress_handler_(progress);
          } catch (...) {
          }
        }
        return;
      }
      case protocol::FileOpKind::CopyDone: {
        protocol::FileCopyDone done{};
        if (!protocol::DecodeFileCopyDone(body, &done)) {
          LogDecodeDropped("copy_done", root);
          return;
        }
        if (file_copy_done_handler_) {
          try {
            file_copy_done_handler_(done);
          } catch (...) {
          }
        }
        return;
      }
      case protocol::FileOpKind::None:
        break;
    }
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
  // 判别键不相交，也不与 Hello 的 "version"、Start 的 "session_id" 冲突，
  // 因此可以安全地插在既有分支之间。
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
  // session.video_feedback（id=25，schema_rev 18）：专有键 recv_bytes + interval_ms，
  // 与任何既有消息不相交（input_stats 用 applied/dropped_stale，stats 用 fps/bitrate_kbps）。
  if (protocol::IsVideoFeedbackJson(root)) {
    protocol::VideoFeedback feedback{};
    if (!protocol::DecodeVideoFeedback(body, &feedback)) {
      ++dropped_messages_;
      return;
    }
    if (video_feedback_handler_) {
      try {
        video_feedback_handler_(feedback);
      } catch (...) {
      }
    }
    return;
  }
  // session.stats（id=8）：schema_rev 18 起被控端每秒发一次（带自适应目标）。
  // 判别必须排除 input_stats（它带 applied/dropped_stale），见 IsStatsJson 的注释。
  if (protocol::IsStatsJson(root)) {
    protocol::Stats stats{};
    if (!protocol::DecodeStats(body, &stats)) {
      ++dropped_messages_;
      return;
    }
    if (stats_handler_) {
      try {
        stats_handler_(stats);
      } catch (...) {
      }
    }
    return;
  }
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
  // 摄像头族（schema_rev 21）。位置必须在锁状态/控制族之前：
  //   * camera_state 也带 state 键（与 session.lock_state 同键），判别必须是
  //     state + camera_id 的组合，且要抢在 lock_state 分支之前；
  //   * camera_start / camera_stop 都带 camera_id，靠「有没有 width/height/fps/kbps」
  //     区分 —— stop 先判会让每一条 start 都变成 stop。
  if (protocol::IsCameraListJson(root)) {
    protocol::CameraList list{};
    if (!protocol::DecodeCameraList(body, &list)) {
      ++dropped_messages_;
      return;
    }
    if (camera_list_handler_) {
      try {
        camera_list_handler_(list);
      } catch (...) {
      }
    }
    return;
  }
  if (protocol::IsCameraStateJson(root)) {
    protocol::CameraState state{};
    if (!protocol::DecodeCameraState(body, &state)) {
      ++dropped_messages_;
      return;
    }
    if (camera_state_handler_) {
      try {
        camera_state_handler_(state);
      } catch (...) {
      }
    }
    return;
  }
  if (protocol::IsCameraStartJson(root)) {
    protocol::CameraStart request{};
    if (!protocol::DecodeCameraStart(body, &request)) {
      ++dropped_messages_;
      return;
    }
    ++camera_requests_handled_;
    protocol::CameraState response{};
    response.camera_id = request.camera_id;
    if (camera_start_handler_) {
      try {
        camera_start_handler_(request, &response);
      } catch (...) {
        response.state = protocol::CameraStreamState::Error;
        response.error_code =
            std::string(protocol::ErrorCodeName(protocol::ErrorCode::Internal));
        response.message = "host camera handler threw";
      }
    } else {
      // 没有处理器 = 本端不是被控端或本构建没有摄像头能力：如实说「不支持」，
      // 不冒充 denied（denied 的处置是"去被控端开授权"，不支持则只能换端/升级）。
      response.state = protocol::CameraStreamState::Error;
      response.error_code =
          std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported));
      response.message = "this endpoint has no camera support";
    }
    (void)SendCameraState(response);
    return;
  }
  if (protocol::IsCameraStopJson(root)) {
    protocol::CameraStop request{};
    if (!protocol::DecodeCameraStop(body, &request)) {
      ++dropped_messages_;
      return;
    }
    ++camera_requests_handled_;
    protocol::CameraState response{};
    response.camera_id = request.camera_id;
    response.state = protocol::CameraStreamState::Stopped;
    if (camera_stop_handler_) {
      try {
        camera_stop_handler_(request, &response);
      } catch (...) {
      }
    }
    (void)SendCameraState(response);
    return;
  }
  // 麦克风族（schema_rev 24，NYCD-154）。位置必须在摄像头族与锁状态族**同一段**里，
  // 且四条判据互斥（见 protocol_dispatch.hpp 的 IsAudio*Json）：
  //   * audio_list  —— 有 devices（本协议里唯一的麦克风表键）；
  //   * audio_state —— 有 audio_id 且 state 能按 AudioStreamState 解析；
  //   * audio_start —— 有 kbps、没有 width/height/detail；
  //   * audio_stop  —— 有 audio_id、没有 kbps。
  if (protocol::IsAudioListJson(root)) {
    protocol::AudioList list{};
    if (!protocol::DecodeAudioList(body, &list)) {
      ++dropped_messages_;
      return;
    }
    // 主控端据此判断对端有没有 Render 端点（PR-2 复核 medium 2）：旧宿主 audio_list
    // 全是 Capture，新主控端请求 Loopback 时必须拒绝而不是静默听成麦克风。
    if (audio_list_handler_) {
      try {
        audio_list_handler_(list);
      } catch (...) {
      }
    }
    return;
  }
  if (protocol::IsAudioStateJson(root)) {
    protocol::AudioState state{};
    if (!protocol::DecodeAudioState(body, &state)) {
      ++dropped_messages_;
      return;
    }
    if (audio_state_handler_) {
      try {
        audio_state_handler_(state);
      } catch (...) {
      }
    }
    return;
  }
  if (protocol::IsAudioStartJson(root)) {
    protocol::AudioStart request{};
    if (!protocol::DecodeAudioStart(body, &request)) {
      ++dropped_messages_;
      return;
    }
    protocol::AudioState response{};
    response.audio_id = request.audio_id;
    if (audio_start_handler_) {
      try {
        audio_start_handler_(request, &response);
      } catch (...) {
        response.state = protocol::AudioStreamState::Error;
        response.error_code =
            std::string(protocol::ErrorCodeName(protocol::ErrorCode::Internal));
        response.message = "host audio handler threw";
      }
    } else {
      // 没有处理器 = 本端不是被控端或本构建没有麦克风能力：如实说「不支持」，
      // 不冒充 denied（denied 的处置是"去被控端开授权"，不支持只能换端/升级）。
      response.state = protocol::AudioStreamState::Error;
      response.error_code =
          std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported));
      response.message = "this endpoint has no audio support";
    }
    (void)SendAudioState(response);
    return;
  }
  if (protocol::IsAudioStopJson(root)) {
    protocol::AudioStop request{};
    if (!protocol::DecodeAudioStop(body, &request)) {
      ++dropped_messages_;
      return;
    }
    protocol::AudioState response{};
    response.audio_id = request.audio_id;
    response.state = protocol::AudioStreamState::Stopped;
    if (audio_stop_handler_) {
      try {
        audio_stop_handler_(request, &response);
      } catch (...) {
      }
    }
    (void)SendAudioState(response);
    return;
  }
  // 被控端外放静音（schema_rev 29，COL-255）。
  //
  // 顺序：state 先判、请求后判。两条判据不重叠（请求取 action∈HostAudioAction 且不含 muted，
  // 回包取 muted），但先判回包让「收到自己发出的状态」这条路径不会被误读成请求。
  // 没有处理器时**如实回不支持**：回 ok=true 会让主控端的静音按钮变灰，而房间里还在响 ——
  // 这是本功能最坏的一种错法（用户以为自己已经让对方安静了）。
  if (protocol::IsHostAudioStateJson(root)) {
    protocol::HostAudioState state{};
    if (!protocol::DecodeHostAudioState(body, &state)) {
      ++dropped_messages_;
      return;
    }
    if (host_audio_state_handler_) {
      try {
        host_audio_state_handler_(state);
      } catch (...) {
      }
    }
    return;
  }
  if (protocol::IsHostAudioJson(root)) {
    protocol::HostAudio request{};
    if (!protocol::DecodeHostAudio(body, &request)) {
      ++dropped_messages_;
      return;
    }
    protocol::HostAudioState state{};
    state.seq = request.seq;
    if (host_audio_handler_) {
      try {
        host_audio_handler_(request, &state);
      } catch (...) {
        state.ok = false;
        state.muted = false;
        state.error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::HostAudioFailed));
        state.message = "host mute handler threw";
      }
    } else {
      state.ok = false;
      state.muted = false;
      state.error_code =
          std::string(protocol::ErrorCodeName(protocol::ErrorCode::HostAudioUnsupported));
      state.message = "this endpoint has no speaker-mute backend";
    }
    (void)SendHostAudioState(state);
    return;
  }
  // 画面开关（schema_rev 36，NYCD-433 任务 B）：幂等的单边事实，没有应答消息 ——
  // 收到就交给处理器（宿主侧据此停/起视频泵），没有 handler 的端（如主控端）
  // 静默忽略即可，不值得为它造一条错误回包。
  if (protocol::IsVideoEnableJson(root)) {
    protocol::VideoEnable request{};
    if (!protocol::DecodeVideoEnable(body, &request)) {
      ++dropped_messages_;
      return;
    }
    if (video_enable_handler_) {
      try {
        video_enable_handler_(request);
      } catch (...) {
      }
    }
    return;
  }
  // 会话控制族（schema_rev 12）：lock_screen / privacy_screen。
  //
  // 位置刻意放在 bye 之前：这一族的 ack 带 message 字段，而 bye 的判据是
  // 「有 code 或 reason 键」。今天两者不撞（ack 用 error_code），但把「可能带自由文本」
  // 的消息排在 bye 前面，是让这条顺序在下一次加字段时也不会突然把控制应答读成结束会话。
  if (protocol::IsLockScreenJson(root)) {
    protocol::LockScreen request{};
    if (!protocol::DecodeLockScreen(body, &request)) {
      ++dropped_messages_;
      return;
    }
    ++control_requests_handled_;
    protocol::LockScreenAck ack{};
    ack.action = protocol::ControlAction::LockScreen;
    ack.seq = request.seq;
    if (lock_screen_handler_) {
      try {
        lock_screen_handler_(request, &ack);
      } catch (...) {
        ack.ok = false;
        ack.error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::Internal));
        ack.message = "host lock handler threw";
      }
    } else {
      // 没有后端时**如实说不支持**：回 ok=true 会让主控端显示「已锁屏」而本机毫无反应，
      // 那是本功能最坏的一种错法（用户离开工位，机器其实没锁）。
      ack.ok = false;
      ack.error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported));
      ack.message = "this host has no session-control backend";
    }
    (void)SendLockScreenAck(ack);
    return;
  }
  if (protocol::IsPrivacyScreenJson(root)) {
    protocol::PrivacyScreen request{};
    if (!protocol::DecodePrivacyScreen(body, &request)) {
      ++dropped_messages_;
      return;
    }
    ++control_requests_handled_;
    protocol::PrivacyScreenAck ack{};
    ack.action = protocol::ControlAction::PrivacyScreen;
    ack.seq = request.seq;
    if (privacy_screen_handler_) {
      try {
        privacy_screen_handler_(request, &ack);
      } catch (...) {
        ack.ok = false;
        ack.error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::Internal));
        ack.message = "host privacy handler threw";
      }
    } else {
      ack.ok = false;
      ack.enabled = false;
      ack.capture_excluded = false;
      ack.input_blocked = false;
      ack.error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported));
      ack.message = "this host has no session-control backend";
    }
    (void)SendPrivacyScreenAck(ack);
    return;
  }
  // 远程解锁（schema_rev 14）。口令在这个作用域里就地消亡：request 析构时清零
  // （std::string 的缓冲区在析构里被释放，但**内容仍可能留在已释放内存里**，所以下面
  // 处理完显式 Zeroize）。这一条是本文件唯一必须如此小心的地方。
  if (protocol::IsUnlockJson(root)) {
    // 口令在 HandleJson 的解析树与 wire 缓冲里还各有一份：作用域守卫保证连解码失败
    // 提前返回也擦掉（生成 codec 内部的 root 由 secret 字段守卫负责；request.password
    // 由下面各路径显式清零）。
    struct UnlockWireWipe {
      json::Value* root;
      std::string_view body;
      ~UnlockWireWipe() {
        if (json::Value* secret = const_cast<json::Value*>(root->Find("password")); secret != nullptr) {
          secret->WipeString();
        }
        if (!body.empty()) {
          SecureZero(const_cast<char*>(body.data()), body.size());
        }
      }
    } wipe{&root, body};
    protocol::Unlock request{};
    if (!protocol::DecodeUnlock(body, &request)) {
      ++dropped_messages_;
      return;
    }
    ++control_requests_handled_;
    protocol::UnlockAck ack{};
    ack.action = protocol::ControlAction::Unlock;
    ack.seq = request.seq;
    if (async_unlock_handler_) {
      // 异步路径：分派立刻返回，ack 由下一拍 Pump 发出。会话循环因此不会在解锁期间停摆
      // （同步路径曾把循环占住 9.6s，传输层据此判死对端 → 通道关闭 → 用户被踢回主页）。
      std::shared_ptr<UnlockAckQueue> queue = unlock_ack_queue_;
      if (queue->busy.exchange(true)) {
        // 上一次解锁还在跑：立刻回 Busy，不排队（排队会让「用户已经在输密码」之后又冒出
        // 一次自动注入）。这条回执是同步的，因为它不花时间。
        ack.ok = false;
        ack.error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::UnlockFailed));
        ack.message = "另一次解锁正在进行，请稍后重试";
      } else {
        AsyncUnlockHandler handler = async_unlock_handler_;
        protocol::Unlock job = request;  // 口令要跟着 job 走：worker 线程里用，用完清零
        std::thread([queue, handler, job]() mutable {
          protocol::UnlockAck done{};
          done.action = protocol::ControlAction::Unlock;
          done.seq = job.seq;
          try {
            handler(job, [queue](const protocol::UnlockAck& result) {
              std::lock_guard<std::mutex> lock(queue->mutex);
              queue->acks.push_back(result);
            });
          } catch (...) {
            done.ok = false;
            done.error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::Internal));
            done.message = "host unlock handler threw";
            std::lock_guard<std::mutex> lock(queue->mutex);
            queue->acks.push_back(done);
          }
          // 口令在 worker 里就地消亡：job 析构前显式清零，别把明文留在已释放内存里。
          SecureZeroString(&job.password);
          queue->busy.store(false);
        }).detach();
        // 本地这份 job 也带着口令：闭包里那份由 worker 清零，这份在这里清。
        SecureZeroString(&job.password);
        // 分派完成：request 里这一份在这里抹掉（root 与 wire 缓冲由作用域守卫负责）。
        SecureZeroString(&request.password);
        return;
      }
    } else if (unlock_handler_) {
      try {
        unlock_handler_(request, &ack);
      } catch (...) {
        ack.ok = false;
        ack.error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::Internal));
        ack.message = "host unlock handler threw";
      }
    } else {
      // 没有后端时如实说「本端没有这条能力」：回 ok=false + CAPABILITY_UNSUPPORTED，
      // 客户端据此显示「远端版本/平台不支持」，而不是让用户对着一个永远失败的按钮试密码。
      ack.ok = false;
      ack.error_code = std::string(protocol::ErrorCodeName(protocol::ErrorCode::CapabilityUnsupported));
      ack.message = "this host has no remote-unlock backend";
    }
    // 口令用过就抹掉：request.password 在这里清，解析树与 wire 缓冲由作用域守卫在返回时清。
    SecureZeroString(&request.password);
    (void)SendUnlockAck(ack);
    return;
  }
  if (protocol::IsUnlockServiceGetJson(root) || protocol::IsUnlockServiceSetJson(root)) {
    const bool set = protocol::IsUnlockServiceSetJson(root);
    protocol::UnlockServiceState state{};
    state.action = protocol::ControlAction::UnlockServiceState;
    bool enabled = false;
    if (set) {
      protocol::UnlockServiceSet request{};
      if (!protocol::DecodeUnlockServiceSet(body, &request)) {
        ++dropped_messages_;
        return;
      }
      state.seq = request.seq;
      enabled = request.enabled;
    } else {
      protocol::UnlockServiceGet request{};
      if (!protocol::DecodeUnlockServiceGet(body, &request)) {
        ++dropped_messages_;
        return;
      }
      state.seq = request.seq;
    }
    ++control_requests_handled_;
    if (unlock_service_handler_) {
      try {
        unlock_service_handler_(set, enabled, &state);
      } catch (...) {
        state.running = false;
        state.available = false;
        state.reason = "host unlock-service handler threw";
      }
    } else {
      state.running = false;
      state.available = false;
      state.reason = "this host has no remote-unlock backend";
    }
    (void)SendUnlockServiceState(state);
    return;
  }
  // 收到对端的控制应答：**必须在这里吃掉**，落到兜底分支会把一条正常 ack 当未知消息
  // 回一条 VERSION_UNSUPPORTED，两端从此互刷错误，看起来像协议坏了。
  //
  // lock_screen_ack / privacy_screen_ack / unlock_ack / unlock_service_state 各自一条分支
  // （v1.32 / v1.33 / v1.36 / v1.35）：桌面主控端要拿它们更新状态（隐私屏含降级位
  // capture_excluded，锁屏含 LockWorkStation 的 OS 错误码，解锁服务含 SCM 真值
  // running/available/reason，解锁含 ok/error_code/message）。
  if (protocol::IsLockScreenAckJson(root)) {
    protocol::LockScreenAck ack{};
    if (!protocol::DecodeLockScreenAck(body, &ack)) {
      LogDecodeDropped("lock_screen_ack", root);
      return;
    }
    ++control_acks_received_;
    if (lock_screen_ack_handler_) {
      try {
        lock_screen_ack_handler_(ack);
      } catch (...) {
      }
    }
    return;
  }
  if (protocol::IsPrivacyScreenAckJson(root)) {
    protocol::PrivacyScreenAck ack{};
    if (!protocol::DecodePrivacyScreenAck(body, &ack)) {
      LogDecodeDropped("privacy_screen_ack", root);
      return;
    }
    ++control_acks_received_;
    if (privacy_screen_ack_handler_) {
      try {
        privacy_screen_ack_handler_(ack);
      } catch (...) {
      }
    }
    return;
  }
  if (protocol::IsUnlockServiceStateJson(root)) {
    protocol::UnlockServiceState state{};
    if (!protocol::DecodeUnlockServiceState(body, &state)) {
      LogDecodeDropped("unlock_service_state", root);
      return;
    }
    ++control_acks_received_;
    if (unlock_service_state_handler_) {
      try {
        unlock_service_state_handler_(state);
      } catch (...) {
      }
    }
    return;
  }
  if (protocol::IsUnlockAckJson(root)) {
    protocol::UnlockAck ack{};
    if (!protocol::DecodeUnlockAck(body, &ack)) {
      LogDecodeDropped("unlock_ack", root);
      return;
    }
    ++control_acks_received_;
    if (unlock_ack_handler_) {
      try {
        unlock_ack_handler_(ack);
      } catch (...) {
      }
    }
    return;
  }
  // 锁屏画面共享的状态推送（schema_rev 32）：方向同样只有被控端→主控端。
  // 桌面主控端消费它（v1.33）：共享起不来时远端只有黑屏，失败原因必须送到界面，
  // 否则用户会把黑屏当断线反复重连。不落兜底分支（那里会回一条 VERSION_UNSUPPORTED）。
  if (protocol::IsLockShareStateJson(root)) {
    protocol::LockShareState state{};
    if (!protocol::DecodeLockShareState(body, &state)) {
      LogDecodeDropped("lock_share_state", root);
      return;
    }
    if (lock_share_state_handler_) {
      try {
        lock_share_state_handler_(state);
      } catch (...) {
      }
    }
    return;
  }
  // 锁状态推送同理：它本来就只有被控端→主控端这一个方向，宿主收到说明对端在回放或者
  // 版本错位。吃掉、计数并交给消费者（桌面主控端据此显示「已锁屏」），不报错。
  if (protocol::IsLockStateJson(root)) {
    protocol::LockState state{};
    if (!protocol::DecodeLockState(body, &state)) {
      LogDecodeDropped("lock_state", root);
      return;
    }
    ++control_acks_received_;
    if (lock_state_handler_) {
      try {
        lock_state_handler_(state);
      } catch (...) {
      }
    }
    return;
  }
  // session.keyframe_request（id=7）：与 bye 共用 reason 键，判据见
  // protocol::IsKeyframeRequestJson（有 code = bye；reason 不是枚举名 = bye 的自由文本）。
  // 这条分支必须排在 bye 分支之前，否则「请求关键帧」会被读成「会话结束」。
  if (protocol::IsKeyframeRequestJson(root)) {
    protocol::KeyframeRequest request{};
    if (!protocol::DecodeKeyframeRequest(body, &request)) {
      ++dropped_messages_;
      return;
    }
    ++keyframe_requests_received_;
    if (keyframe_handler_) {
      try {
        (void)keyframe_handler_(request);
      } catch (...) {
      }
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
  // session.config（id=5）：运行中重协商编码参数。判据见 protocol::IsConfigJson。
  // 会话层不判定「能不能编」—— 它把问题交给 runner 注入的钩子（能力真值来自平台层
  // QueryCaps），只在 NotSupported 时把结果翻译成线上错误码。没有钩子 = 不表态，
  // 保持既有行为（老会话根本不会发这条）。
  if (protocol::IsConfigJson(root)) {
    protocol::Config requested{};
    if (!protocol::DecodeConfig(body, &requested)) {
      ++dropped_messages_;
      return;
    }
    if (config_handler_) {
      Status capable = Status::Internal;
      try {
        capable = config_handler_(requested);
      } catch (...) {
        capable = Status::Internal;
      }
      if (capable == Status::NotSupported) {
        (void)SendError(protocol::ErrorCode::CapabilityUnsupported,
                        "requested CONFIG exceeds this endpoint's encoder capabilities", false);
      }
    }
    return;
  }
  // session.error（id=10）：判据见 protocol::IsErrorJson。
  //
  // 这一条必须**排在 bye 之前**，而且 bye 的判据不能再是「有 code 或 reason」：
  // error 的 code 是必填的，旧判据会把每一条错误都读成「对端要结束会话」。
  // 现在按消息类型分流，再按错误码分类（HandlePeerError）：非致命的只记账 + 上报，
  // 会话继续；致命的才结束会话（ReleaseCause::PeerError，与正常 bye 分开记）。
  if (protocol::IsErrorJson(root)) {
    protocol::Error error{};
    if (!protocol::DecodeError(body, &error)) {
      ++dropped_messages_;
      return;
    }
    HandlePeerError(error, now_ms);
    return;
  }
  if (protocol::IsByeJson(root)) {
    protocol::Bye bye;
    protocol::DecodeBye(body, &bye);  // 字段全可选，解码失败也按 bye 处理
    peer_bye_ = true;
    phase_ = SessionPhase::Closed;
    FireBoth(ReleaseCause::Bye, now_ms);
    return;
  }
  // 认不出来的 JSON 必须**明确回错**（schema_rev 12），不能静默丢弃。
  //
  // 为什么这条很重要：主控端加了锁屏/隐私屏按钮之后，老宿主收到的是自己不认识的消息。
  // 静默丢弃的表现是「点了没反应」—— 用户分不清是网络、是按钮、还是宿主太旧；
  // 而主控端也没有任何可判定的信号去显示「远端版本不支持」。回一条
  // VERSION_UNSUPPORTED 之后，客户端至少能把这句话说出来。
  //
  // 为什么仍要 ++dropped_messages_：这条计数器是「本端没处理掉的会话消息」的既有事实，
  // 与「有没有回错」是两件事，混在一起会让既有的长稳口径整体漂移。
  ++dropped_messages_;
  ++unsupported_messages_;
  // 回错要限速（2026-12-03，审查 6.2）：这条兜底分支不只接低频控制消息，也接高频通道
  // （光标 40–80 B、最高 60 Hz）。不限速时，新端给老端发光标 = 老端每秒回 60 条
  // session.error，而每条都要编码、入队、写 socket，新端再逐条记日志 —— 三处同时被打，
  // 而 fatal=false 让会话看起来还活着。第一条仍然回：没有任何反馈的话，排障只能靠猜。
  // 判据用单调时钟（Pump 传进来的 now_ms），不用墙钟，也不看分派顺序。
  const bool reply_due =
      !unsupported_replied_ ||
      (now_ms >= last_unsupported_reply_ms_ &&
       now_ms - last_unsupported_reply_ms_ >=
           static_cast<std::uint64_t>(config_.unsupported_reply_interval_ms));
  if (!reply_due) {
    // 不静默丢：压下去的条数单独计，否则「对端发了 100 条我不认识的消息」与「我只回了 1 条」
    // 在日志里分不开，而两者的处置完全不同（前者要去改对端，后者只是节流）。
    ++unsupported_replies_suppressed_;
    return;
  }
  unsupported_replied_ = true;
  last_unsupported_reply_ms_ = now_ms;
  (void)SendError(protocol::ErrorCode::VersionUnsupported,
                  "unsupported session message (peer may be newer than this host)", false);
}

void PeerSession::LogDecodeDropped(const char* kind, const json::Value& root) {
  // 计数在这里加，不在调用点：57 处 `++dropped_messages_` 各自加一次、漏掉一处，
  // 「日志里有一条、计数器里没有」就会悄悄出现，而两者本来是要互相校验的。
  ++dropped_messages_;
  const std::uint64_t now_ms = NowMs(clock_);
  if (now_ms >= decode_drop_log_window_ms_ &&
      now_ms - decode_drop_log_window_ms_ >= kDecodeDropLogWindowMs) {
    decode_drop_log_window_ms_ = now_ms;
    decode_drop_log_budget_ = kDecodeDropLogBurst;
    if (decode_drop_log_suppressed_ > 0) {
      std::printf("session.drop_suppressed suppressed=%llu window_ms=%llu\n",
                  static_cast<unsigned long long>(decode_drop_log_suppressed_),
                  static_cast<unsigned long long>(kDecodeDropLogWindowMs));
      std::fflush(stdout);
      decode_drop_log_suppressed_ = 0;
    }
  }
  if (decode_drop_log_budget_ == 0) {
    ++decode_drop_log_suppressed_;
    return;
  }
  --decode_drop_log_budget_;

  const std::string keys = DropLogKeysOf(root);
  // status 是固定值：生成器的 Decode* 一律返回 bool，失败即「必填键缺失/类型不符」，
  // 也就是 Status::InvalidArgument —— 写成变量反而会让人以为这里能报出别的状态。
  std::printf("file_op_dropped kind=%s status=InvalidArgument keys=%s\n", kind, keys.c_str());
  std::fflush(stdout);
}

void PeerSession::HandleInput(const protocol::Input& input, std::uint64_t now_ms) {
  const std::string direction =
      input.direction_hint.empty() ? InboundInputDirection() : input.direction_hint;
  Touch(direction, now_ms);
  ++input_applied_;
  if (input_handler_) {
    input_handler_(input, direction);
  }
}

void PeerSession::HandleText(const protocol::Text& text, std::uint64_t now_ms) {
  const std::string direction = InboundInputDirection();
  Touch(direction, now_ms);
  if (text_handler_) {
    text_handler_(text, direction);
  }
}

void PeerSession::HandlePeerError(const protocol::Error& error, std::uint64_t now_ms) {
  ++errors_received_;
  last_error_code_ = error.code;
  const bool fatal = IsFatalPeerError(error);
  // 日志里带 fatal 的**判定结果**而不是原始字段：白名单命中时字段是 false，
  // 只打字段会让「为什么断了」看起来自相矛盾。
  std::fprintf(stderr, "peer_session: session.error code=%s fatal=%s message=%s\n",
               error.code.c_str(), fatal ? "true" : "false", error.message.c_str());
  // 先上报再决定结束：致命错误也要让上层看见具体码，否则它只知道「会话没了」。
  if (error_handler_) {
    try {
      error_handler_(error);
    } catch (...) {
    }
  }
  if (!fatal) {
    return;  // 可继续的错误：会话状态、通道、媒体/输入路径一律不动
  }
  // 致命错误 = 对端要求结束会话。peer_bye_ 沿用「对端要收工」的语义（runner 据此退出
  // 且**不**重连），具体的区别记在 ReleaseCause::PeerError 与 last_error_code_ 上。
  peer_bye_ = true;
  phase_ = SessionPhase::Closed;
  FireBoth(ReleaseCause::PeerError, now_ms);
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
  if (stream_id == kAudioStreamId) {
    // 第三路（麦克风）：单独一路，理由见 kDirectionHostAudio 的注释。
    return kDirectionHostAudio;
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

media::VideoReceiver* PeerSession::ReceiverFor(const std::string& direction) {
  auto& slot = receivers_[direction];
  if (!slot) {
    slot = std::make_unique<media::VideoReceiver>();
  }
  return slot.get();
}

}  // namespace session
}  // namespace nycdesk
