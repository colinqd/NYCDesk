// NYCDesk 桌面 FFI v1 实现（纯 C ABI 边界）。
//
// 这里只做三件事：
//   1. 把 C 参数翻译成既有产品 API 的调用（CreateVideoRenderer / CreateRendererForTexture /
//      CreateLocalInputSource / RunHost / RunClient）；
//   2. 把既有 Status 翻译成稳定的负错误码（docs/desktop-ffi-v1.md §4）；
//   3. 管理实例私有线程与回调槽。
//
// 不做的事：协议编解码、会话状态机、D3D11/线程调度细节。任何一项下沉到这里都会让
// 「同一逻辑三端各写一份」的复制工程问题回来（boundary 纪律的同一条理由）。

#include "nycdesk_ffi.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// 平台差异（共享纹理 / 解码 / 验签）只在这个头里分派，主文件两个平台同形。
#include "ffi_platform.hpp"
#if defined(_WIN32)
#include "precise_sleep.hpp"
#endif

#include "ffi_status.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/common/zeroize.hpp"
#include "nycdesk/common/text.hpp"
#include "nycdesk/input/local_input.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/media/decoder.hpp"
#include "nycdesk/media/viewer.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/session/clipboard_bridge.hpp"
#include "nycdesk/session/file_manager_bridge.hpp"
#include "nycdesk/media/audio_player.hpp"
#include "nycdesk/session/audio_client.hpp"
#include "nycdesk/session/video_enable_control.hpp"
#include "nycdesk/session/cursor_client.hpp"
#include "nycdesk/session/link_info.hpp"
#include "nycdesk/session/p2p_wiring.hpp"
#include "nycdesk/session/receive_budget.hpp"
#include "nycdesk/session/recording_control.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/transport/tls.hpp"
#include "nycdesk/signaling/punch_source.hpp"
#include "nycdesk/signaling/session_bootstrap.hpp"
#include "nycdesk/transport/net_local.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace {

using nycdesk::Status;
using nycdesk::media::LocalInputEvent;
using nycdesk::media::LocalInputSource;
using nycdesk::media::VideoRenderer;

constexpr char kVersionString[] = "1.37.0";

// 单条文本上限（UTF-8 字节）。文本是整段发送，64 KiB 已远超正常输入法一次上屏的
// 长度；允许任意长度只会让一次误传把发送队列占满，挤掉后续所有输入事件。
constexpr std::uint32_t kMaxTextBytes = 64u * 1024u;

// 映射表本体在 ffi_status.hpp（constexpr，带全覆盖 static_assert）。这里只保留一条诊断：
// ChainIncomplete 在本 ABI 上不可达，真出现说明调用方用错了 pin 口径，需要一行日志指向
// 「证书链」而不是笼统的内部错误。
int32_t ToFfi(Status status) noexcept {
  if (status == Status::ChainIncomplete) {
    std::fprintf(stderr, "ffi: 对端证书链不完整（TLS_CHAIN_INCOMPLETE）\n");
  }
  return nycdesk::ffi::StatusToFfi(status);
}

struct State;

namespace {

// 声音状态 → FFI 枚举。映射只此一份：界面按枚举分支，字符串分支一旦漂移，
// 同一个 denied 会出现两种文案。
int32_t FfiAudioState(nycdesk::protocol::AudioStreamState state) {
  switch (state) {
    case nycdesk::protocol::AudioStreamState::Starting:
      return NYCDESK_AUDIO_STATE_STARTING;
    case nycdesk::protocol::AudioStreamState::Streaming:
      return NYCDESK_AUDIO_STATE_STREAMING;
    case nycdesk::protocol::AudioStreamState::Denied:
      return NYCDESK_AUDIO_STATE_DENIED;
    case nycdesk::protocol::AudioStreamState::Error:
      return NYCDESK_AUDIO_STATE_ERROR;
    case nycdesk::protocol::AudioStreamState::Stopped:
      return NYCDESK_AUDIO_STATE_OFF;
  }
  return NYCDESK_AUDIO_STATE_OFF;
}

// 错误码字符串 → FFI 枚举。四条各有不同的下一步动作（插设备 / 关占用者 / 等对端授权 /
// 本端不支持），合并成一个"失败"会让界面只能说一句"失败了"。
int32_t FfiAudioError(const std::string& code) {
  if (code == "AUDIO_NO_DEVICE") {
    return NYCDESK_AUDIO_ERR_NO_DEVICE;
  }
  if (code == "AUDIO_BUSY") {
    return NYCDESK_AUDIO_ERR_BUSY;
  }
  if (code == "AUDIO_DENIED") {
    return NYCDESK_AUDIO_ERR_DENIED;
  }
  if (code == "CAPABILITY_UNSUPPORTED") {
    return NYCDESK_AUDIO_ERR_UNSUPPORTED;
  }
  return code.empty() ? NYCDESK_AUDIO_ERR_NONE : NYCDESK_AUDIO_ERR_FAILED;
}

int32_t FfiHostAudioError(const std::string& code) {
  if (code == "HOST_AUDIO_UNSUPPORTED") {
    return NYCDESK_HOST_AUDIO_ERR_UNSUPPORTED;
  }
  if (code == "HOST_AUDIO_FAILED") {
    return NYCDESK_HOST_AUDIO_ERR_FAILED;
  }
  return code.empty() ? NYCDESK_HOST_AUDIO_ERR_NONE : NYCDESK_HOST_AUDIO_ERR_FAILED;
}

int32_t FfiPrivacyError(const std::string& code) {
  if (code == "CAPABILITY_UNSUPPORTED" || code == "VERSION_UNSUPPORTED") {
    return NYCDESK_PRIVACY_ERR_UNSUPPORTED;
  }
  return code.empty() ? NYCDESK_PRIVACY_ERR_NONE : NYCDESK_PRIVACY_ERR_FAILED;
}

int32_t FfiLockError(const std::string& code) {
  if (code == "CAPABILITY_UNSUPPORTED" || code == "VERSION_UNSUPPORTED") {
    return NYCDESK_LOCK_ERR_UNSUPPORTED;
  }
  return code.empty() ? NYCDESK_LOCK_ERR_NONE : NYCDESK_LOCK_ERR_FAILED;
}

int32_t FfiUnlockServiceError(const std::string& code) {
  if (code == "CAPABILITY_UNSUPPORTED" || code == "VERSION_UNSUPPORTED") {
    return NYCDESK_UNLOCK_SERVICE_ERR_UNSUPPORTED;
  }
  return code.empty() ? NYCDESK_UNLOCK_SERVICE_ERR_NONE : NYCDESK_UNLOCK_SERVICE_ERR_FAILED;
}

// 协议枚举 → FFI 常量：显式 switch 而不是 static_cast，协议侧加值时编译器会提醒这里。
int32_t FfiLockShareState(nycdesk::protocol::LockSharePhase phase) {
  switch (phase) {
    case nycdesk::protocol::LockSharePhase::Stopped:
      return NYCDESK_LOCK_SHARE_STOPPED;
    case nycdesk::protocol::LockSharePhase::Sharing:
      return NYCDESK_LOCK_SHARE_SHARING;
    case nycdesk::protocol::LockSharePhase::Failed:
      return NYCDESK_LOCK_SHARE_FAILED;
  }
  return NYCDESK_LOCK_SHARE_STOPPED;
}

int32_t FfiLockShareReason(nycdesk::protocol::LockShareReason reason) {
  switch (reason) {
    case nycdesk::protocol::LockShareReason::Ok:
      return NYCDESK_LOCK_SHARE_REASON_OK;
    case nycdesk::protocol::LockShareReason::ServiceUnavailable:
      return NYCDESK_LOCK_SHARE_REASON_SERVICE_UNAVAILABLE;
    case nycdesk::protocol::LockShareReason::ServiceBusy:
      return NYCDESK_LOCK_SHARE_REASON_SERVICE_BUSY;
    case nycdesk::protocol::LockShareReason::ServiceTooOld:
      return NYCDESK_LOCK_SHARE_REASON_SERVICE_TOO_OLD;
    case nycdesk::protocol::LockShareReason::Local:
      return NYCDESK_LOCK_SHARE_REASON_LOCAL;
  }
  return NYCDESK_LOCK_SHARE_REASON_OK;
}

}  // namespace

// 落帧回调的 ctx。
// 为什么不是 NycdeskInstance*：nycdesk_destroy 等不到 session_done 时会 detach 会话线程
// 再 delete 实例，而会话线程落帧后仍会回调 OnRendererFrameReady —— 那时 instance 已经是
// 释放后的内存。这里只留一个 weak_ptr：实例已死就安静丢掉这一帧，绝不读野指针。
// 所有权：State 持有一份，且回调只在「调用 Present 的那段代码持有 shared_ptr<State>」时触发
// （会话线程的落帧 lambda 在 Present 期间持有 owner），所以回调期间 ctx 一定有效。
struct FrameEventCtx {
  std::weak_ptr<State> state;
};

// 会话线程的长期状态。用 shared_ptr 持有：listen 在没有客户端时会阻塞在 Accept，
// destroy 等不到时只能 detach —— 线程手里必须有状态的所有权，否则就是 use-after-free。
struct State {
  mutable std::mutex mutex;
  NycdeskEventCallback event_callback{nullptr};
  void* event_ctx{nullptr};
  NycdeskInputCallback input_callback{nullptr};
  void* input_ctx{nullptr};
  std::string last_error;
  int32_t last_error_code{NYCDESK_OK};
  bool accepting_callbacks{true};
  // v1.19：本次会话观察到的对端证书 SPKI（64 hex）。成功时 = 校验过的身份，失败时 =
  // 最后一次握手中对方实际出示的那个。nycdesk_peer_pin 读它，错 pin 的报错文案也用它。
  std::string peer_pin;
  // 本次连接配置里那条 pin（空 = 没配，身份交给配对码）。只用于「对方是 X，你配置的是 Y」。
  std::string configured_pin;

  std::thread session;
  bool session_finished{true};
  std::atomic<bool> session_running{false};
  // v1.13（COL-77）：会话**真的**建立（通道 Open + 配对通过）。session_running 是
  // 「线程在跑」，它在拨号前就置 1，失败要等超时才收敛；壳不能拿它当已连接。
  std::atomic<bool> session_established{false};
  // v1.36：本次客户端会话是否走 TLS（由 StartClientSession 按 config.tls.enabled 记录，
  // 新会话/断开/线程结束时清零）。远程解锁只在这条为 true 时可用/可发 —— 即使开发环境
  // 设了 NYCDESK_ALLOW_PLAINTEXT=1，口令也不走明文通道。
  bool session_tls{false};
  // 常驻会话的取消标志：nycdesk_disconnect 置位，worker 在每轮之间检查。
  std::atomic<bool> cancel_requested{false};
  // 被控端监听的停止标志：交给 HostConfig::stop_requested，RunHost 的 accept 循环
  // 每拍（200ms）检查它。没有它时 disconnect 收不走 listen 线程（NYCD-351 N-02）。
  std::atomic<bool> stop_requested{false};
  std::condition_variable session_done;

  // shared_ptr：nycdesk_input_release_all 与并发 enable(0)/destroy 各自持有一份引用，
  // 解锁后调用 Stop/ReleaseAll 时对象不会在另一条线程里被 delete（NYCD-351 N-06）。
  std::shared_ptr<LocalInputSource> input{nullptr};
  // v1.5 锁定态：Raw Input 的鼠标位移直送会话（不经过 Dart），键盘在 sink 里丢弃。
  std::atomic<bool> forward_relative{false};
  // 采集是否是本模式启动的：只有本模式启动的才由本模式停，否则会把调用方自己的采集掐掉。
  bool forward_relative_started_input{false};
  // v1.3 主控端输入注入：仅常驻会话挂载，与会话线程共享同一队列。
  std::shared_ptr<nycdesk::session::InputInjector> injector{nullptr};
  // v1.12 多屏：当前选中的目标屏（0 = 主屏）。nd_send_input 每条都按它填 display_id，
  // display_target 负责把「换采集目标」这件事送进会话线程（见 nycdesk_select_display）。
  std::uint32_t selected_display{0};
  std::shared_ptr<nycdesk::session::DisplayTarget> display_target{nullptr};
  // 对端屏表（被控端 session.start.displays，schema_rev 10）。空 = 老被控端/未收到 = 单屏。
  std::vector<nycdesk::protocol::Display> remote_displays;
  // 共享所有权：会话线程的帧回调会复制一份 renderer，texture_release 之后仍能
  // 安全 Present 完当前帧，析构交给 deleter，绝不出现 use-after-free。
  std::shared_ptr<VideoRenderer> renderer{nullptr};  // 实例拥有的纹理渲染器
  int64_t texture_token{0};
  // 落帧回调的 ctx（见 FrameEventCtx）。与渲染器同寿：纹理释放时一起摘掉。
  std::shared_ptr<FrameEventCtx> frame_event_ctx{nullptr};
  // 帧几何与帧级失败：FRAME_READY / FRAME_FAILED 的 payload 都指向这里的固定缓冲。
  // 为什么不用栈上局部数组：回调是 NativeCallable.listener，在 Dart isolate 上异步执行，
  // 栈帧早就没了；指向临时内存的 payload 等于把悬垂指针交给 Dart。
  std::uint32_t frame_width{0};
  std::uint32_t frame_height{0};
  std::uint32_t texture_width{0};
  std::uint32_t texture_height{0};
  int32_t frame_failure_reason{NYCDESK_FRAME_REASON_NONE};
  // schema_rev 7（M6）：对端 START 报的「采集是否画了光标」。桌面壳据此决定锁定态
  // 藏不藏本地光标；没收到 START（无码主机/老对端）保持 0 = 不画 = 不藏（失败安全）。
  int32_t remote_cursor_baked{0};
  // 光标通道的接收侧（schema_rev 26）。**自带锁**（CursorClient 内部有 mutex）：
  // 会话线程写、Dart 的 UI 线程轮询读，状态机不能靠 State::mutex 一把锁兜住
  // （它已经在很多热路径上，再塞进 60 Hz 的读会放大争用）。
  nycdesk::session::CursorClient cursor_client;
  // v1.7（Q1）：最近一次 session.input_stats 快照。累计计数，读方自己算增量。
  nycdesk::protocol::InputStats input_stats{};
  // v1.8（Q2）：输入往返延迟（毫秒），0 = 还没测到样本。
  std::uint32_t input_rtt_ms{0};
  std::array<std::uint8_t, 8> frame_ready_payload{{0, 0, 0, 0, 0, 0, 0, 0}};
  std::array<std::uint8_t, 12> frame_failed_payload{{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};
  // v1.16 文件互传桥（schema_rev 21）。常驻会话才挂；空 = 这条通道不存在。
  std::shared_ptr<nycdesk::session::FileTransferBridge> file_transfer{nullptr};
  // v1.20 摄像头：起停请求（UI 线程登记，会话线程发出去）。
  std::shared_ptr<nycdesk::session::CameraControl> camera_control{nullptr};
  // 摄像头那块**独立**的共享纹理。与桌面纹理分开是刻意的：共用一个渲染器时，
  // 两路帧会互相覆盖（桌面 60fps 会把 15fps 的摄像头帧盖成跳帧）。
  std::shared_ptr<VideoRenderer> camera_renderer{nullptr};
  std::shared_ptr<FrameEventCtx> camera_frame_ctx{nullptr};
  int32_t camera_state{NYCDESK_CAMERA_STATE_OFF};
  std::string camera_message;
  std::uint32_t camera_frame_width{0};
  std::uint32_t camera_frame_height{0};
  std::uint32_t camera_stream_width{0};
  std::uint32_t camera_stream_height{0};
  std::uint32_t camera_stream_fps{0};
  std::uint64_t camera_frames{0};
  bool camera_occluded{false};
  // 事件 payload 缓冲：回调是异步派发的，指针必须指向活到下一次派发的地方。
  std::array<std::uint8_t, 4> camera_state_payload{{0, 0, 0, 0}};
  std::array<std::uint8_t, 8> camera_frame_payload{{0, 0, 0, 0, 0, 0, 0, 0}};

  // v1.22 声音与静音（schema_rev 29，COL-255）。
  //   audio_playback：本机播放后端（解码 + 外放）。由一个 unique_ptr 持有 —— 会话线程可能
  //     在 destroy 之后还活着（detach），State 被 shared_ptr 续命，后端也必须跟着它活。
  //   audio_control / host_audio_control：两份请求通道 + 对端回报的**真实**状态。
  // 三者都只在常驻会话里挂载：一次性会话（connect）不该因为这一族多出任何一行行为。
  std::unique_ptr<nycdesk::media::AudioPlaybackBackend> audio_playback;
  std::shared_ptr<nycdesk::session::AudioControl> audio_control{nullptr};
  std::shared_ptr<nycdesk::session::HostAudioControl> host_audio_control{nullptr};
  // 画面开关（schema_rev 36，NYCD-433 任务 B）：会话页 lane 驱动的请求通道。
  std::shared_ptr<nycdesk::session::VideoEnableControl> video_enable_control{nullptr};
  int32_t audio_state{NYCDESK_AUDIO_STATE_OFF};
  int32_t audio_error{NYCDESK_AUDIO_ERR_NONE};
  std::string audio_message;
  int32_t host_audio_have_state{0};
  int32_t host_audio_ok{0};
  int32_t host_audio_muted{0};
  int32_t host_audio_error{NYCDESK_HOST_AUDIO_ERR_NONE};
  std::string host_audio_message;
  std::array<std::uint8_t, 8> audio_state_payload{{0, 0, 0, 0, 0, 0, 0, 0}};
  std::array<std::uint8_t, 8> host_audio_state_payload{{0, 0, 0, 0, 0, 0, 0, 0}};

  // v1.32 隐私屏（schema_rev 12）：请求通道 + 最近一次 ack 快照。
  std::shared_ptr<nycdesk::session::PrivacyScreenClient> privacy_screen{nullptr};
  int32_t privacy_have_state{0};
  int32_t privacy_ok{0};
  int32_t privacy_enabled{0};
  int32_t privacy_capture_excluded{0};
  int32_t privacy_input_blocked{0};
  int32_t privacy_error{NYCDESK_PRIVACY_ERR_NONE};
  std::uint32_t privacy_seq{0};
  int32_t privacy_pending{0};
  std::string privacy_message;
  std::array<std::uint8_t, 12> privacy_state_payload{{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};

  // v1.34 锁屏远端（schema_rev 12/13/32）：请求通道 + 最近一次 ack / lock_state /
  // lock_share_state 快照。lock_message 取「最近一次 ack 或 lock_share_state 的说明」——
  // 界面只有一条 message 出口，失败时它要能说出是锁屏失败还是画面共享没起来。
  std::shared_ptr<nycdesk::session::LockScreenClient> lock_screen{nullptr};
  int32_t lock_have_state{0};
  int32_t lock_ok{0};
  int32_t lock_locked{0};
  int32_t lock_error{0};
  int32_t lock_error_code{NYCDESK_LOCK_ERR_NONE};
  std::uint32_t lock_seq{0};
  int32_t lock_pending{0};
  int32_t lock_have_lock_state{0};
  std::uint32_t lock_state_seq{0};
  int32_t lock_share_state{NYCDESK_LOCK_SHARE_STOPPED};
  int32_t lock_share_reason{NYCDESK_LOCK_SHARE_REASON_OK};
  std::uint32_t lock_share_seq{0};
  std::string lock_message;
  std::array<std::uint8_t, 12> lock_ack_payload{{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};
  std::array<std::uint8_t, 12> lock_state_payload{{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};

  // v1.35 解锁服务（schema_rev 14）：请求通道 + 最近一次 unlock_service_state 快照。
  // unlock_message 是最近一次回包的 reason（SCM 原话，绝不含口令/密钥/管道名）。
  std::shared_ptr<nycdesk::session::UnlockServiceClient> unlock_service{nullptr};
  int32_t unlock_have_state{0};
  int32_t unlock_running{0};
  int32_t unlock_available{0};
  int32_t unlock_error_code{NYCDESK_UNLOCK_SERVICE_ERR_NONE};
  std::uint32_t unlock_seq{0};
  int32_t unlock_pending{0};
  std::string unlock_message;
  std::array<std::uint8_t, 12> unlock_state_payload{{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};

  // v1.36 远程解锁（schema_rev 14）：请求通道 + 最近一次 unlock_ack 快照。
  // unlock_ack_message 只来自 ack 或本地错误说明；口令绝不进快照/事件/message。
  std::shared_ptr<nycdesk::session::UnlockClient> unlock{nullptr};
  int32_t unlock_ack_have_state{0};
  int32_t unlock_ack_ok{0};
  int32_t unlock_ack_error{NYCDESK_UNLOCK_ERR_NONE};
  std::uint32_t unlock_ack_seq{0};
  int32_t unlock_ack_pending{0};
  std::string unlock_ack_message;
  std::array<std::uint8_t, 12> unlock_ack_payload{{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};

  // v1.37 桌面端录像（NYCD-499）：两路录制器（桌面 stream 0 / 摄像头 stream 1）。常驻会话才挂；
  // 快照/message/path 直接读录制器（单一真相），这里只保留事件 payload 的固定缓冲。
  std::shared_ptr<nycdesk::session::RecordingControl> recording_control{nullptr};
  std::array<std::array<std::uint8_t, 8>, 2> recording_state_payload{
      {std::array<std::uint8_t, 8>{{0, 0, 0, 0, 0, 0, 0, 0}},
       std::array<std::uint8_t, 8>{{0, 0, 0, 0, 0, 0, 0, 0}}}};

  // v1.21 信令诊断（NYCD-178）：这次会话经没经服务器、服务端 pin 校验过没有、
  // lookup 用了多久、最终走的通道。写方是会话线程（解析完一次写一次），读方是 UI 线程。
  NycdeskSignalingInfo signaling_info{};
  std::string signaling_server;
  std::string signaling_endpoint;
  // 信令连接必须活到会话结束：打洞端点交换与 punch_offer 转推都走它（NYCD-166 的同一条理由）。
  // 解析函数返回后它没有别的持有者，放开手会话线程就会打洞打到一个已关闭的连接上。
  std::shared_ptr<nycdesk::signaling::Client> signaling_client;

  // 最近一次传输事件的快照：payload 只在回调期间有效，异步的 Dart 必须从这里取。
  NycdeskTransferInfo transfer_snapshot{};
  std::string transfer_name;
  std::string transfer_peer;
  std::string transfer_path;
  std::string transfer_detail;

  // v1.27 剪贴板（schema_rev 34）。后端由本层建一次并跨会话复用（与播放后端同一条理由：
  // 建后端不碰用户剪贴板，读才碰）。桥每场会话重建 —— 它持有 PeerSession 的处理器。
  std::unique_ptr<nycdesk::session::ClipboardBackend> clipboard_backend{nullptr};
  std::shared_ptr<nycdesk::session::ClipboardBridge> clipboard{nullptr};
  std::string clipboard_hint;
  std::string clipboard_detail;
  std::array<std::uint8_t, 4> clipboard_state_payload{{0, 0, 0, 0}};

  // v1.24 文件管理写操作（schema_rev 31）。请求只入队；应答/进度/结束以生成 codec 的
  // JSON 交出，Dart 侧解同一份消息 —— 这一层不复制字段表。
  std::shared_ptr<nycdesk::session::FileManagerBridge> file_manager{nullptr};
  std::string file_op_json;
  int32_t file_op_kind{-1};
};

// 新一轮会话的锁屏状态清零（持 state->mutex 调用）。宿主在会话结束时已经撤掉锁屏画面
// 共享，上一场的 locked/seq/失败原因不能带进新会话；payload 也一起清零，随后 StartClientSession
// 在锁外用这条全零 payload 发一条 LOCK_STATE 事件，让界面清掉自己的去重水位。
void ResetLockScreenStateLocked(State* state) {
  state->lock_have_state = 0;
  state->lock_ok = 0;
  state->lock_locked = 0;
  state->lock_error = 0;
  state->lock_error_code = NYCDESK_LOCK_ERR_NONE;
  state->lock_seq = 0;
  state->lock_pending = 0;
  state->lock_have_lock_state = 0;
  state->lock_state_seq = 0;
  state->lock_share_state = NYCDESK_LOCK_SHARE_STOPPED;
  state->lock_share_reason = NYCDESK_LOCK_SHARE_REASON_OK;
  state->lock_share_seq = 0;
  state->lock_message.clear();
  state->lock_ack_payload.fill(0);
  state->lock_state_payload.fill(0);
}

// 新一轮会话的解锁服务状态清零（持 state->mutex 调用）。上一场的 running/available/seq
// 不能带进新会话；随后 StartClientSession 在锁外用全零 payload 发一条
// UNLOCK_SERVICE_STATE 事件，让界面清掉自己的 seq 水位（新会话 seq 从 1 重新数）。
void ResetUnlockServiceStateLocked(State* state) {
  state->unlock_have_state = 0;
  state->unlock_running = 0;
  state->unlock_available = 0;
  state->unlock_error_code = NYCDESK_UNLOCK_SERVICE_ERR_NONE;
  state->unlock_seq = 0;
  state->unlock_pending = 0;
  state->unlock_message.clear();
  state->unlock_state_payload.fill(0);
}

// 新一轮会话的远程解锁状态清零（持 state->mutex 调用）。上一场的 ack 结论/seq 不能带进
// 新会话；随后 StartClientSession 在锁外用全零 payload 发一条 UNLOCK_STATE 事件，让界面
// 清掉自己的去重水位。
void ResetUnlockRequestStateLocked(State* state) {
  state->unlock_ack_have_state = 0;
  state->unlock_ack_ok = 0;
  state->unlock_ack_error = NYCDESK_UNLOCK_ERR_NONE;
  state->unlock_ack_seq = 0;
  state->unlock_ack_pending = 0;
  state->unlock_ack_message.clear();
  state->unlock_ack_payload.fill(0);
}

// 录制事件 payload（8 字节小端：int32 kind、int32 state）。持 state->mutex 调用。
void SetRecordingPayloadLocked(State* state, int32_t kind, int32_t value) {
  const std::size_t slot = kind == NYCDESK_RECORD_KIND_CAMERA ? 1u : 0u;
  const int32_t kind_value = kind;
  const int32_t state_value = value;
  std::memcpy(state->recording_state_payload[slot].data(), &kind_value, sizeof(kind_value));
  std::memcpy(state->recording_state_payload[slot].data() + sizeof(kind_value), &state_value,
              sizeof(state_value));
}

// UnlockError 的数值必须与公开 ABI 的 NYCDESK_UNLOCK_ERR_* 一一对应（FFI 直接 cast）。
static_assert(static_cast<int32_t>(nycdesk::session::UnlockError::None) == NYCDESK_UNLOCK_ERR_NONE,
              "UnlockError::None 必须等于 NYCDESK_UNLOCK_ERR_NONE");
static_assert(static_cast<int32_t>(nycdesk::session::UnlockError::Unsupported) ==
                  NYCDESK_UNLOCK_ERR_UNSUPPORTED,
              "UnlockError::Unsupported 必须等于 NYCDESK_UNLOCK_ERR_UNSUPPORTED");
static_assert(static_cast<int32_t>(nycdesk::session::UnlockError::WrongPassword) ==
                  NYCDESK_UNLOCK_ERR_WRONG_PASSWORD,
              "UnlockError::WrongPassword 必须等于 NYCDESK_UNLOCK_ERR_WRONG_PASSWORD");
static_assert(static_cast<int32_t>(nycdesk::session::UnlockError::NotLocked) ==
                  NYCDESK_UNLOCK_ERR_NOT_LOCKED,
              "UnlockError::NotLocked 必须等于 NYCDESK_UNLOCK_ERR_NOT_LOCKED");
static_assert(static_cast<int32_t>(nycdesk::session::UnlockError::Unavailable) ==
                  NYCDESK_UNLOCK_ERR_UNAVAILABLE,
              "UnlockError::Unavailable 必须等于 NYCDESK_UNLOCK_ERR_UNAVAILABLE");
static_assert(static_cast<int32_t>(nycdesk::session::UnlockError::Disabled) ==
                  NYCDESK_UNLOCK_ERR_DISABLED,
              "UnlockError::Disabled 必须等于 NYCDESK_UNLOCK_ERR_DISABLED");
static_assert(static_cast<int32_t>(nycdesk::session::UnlockError::Failed) ==
                  NYCDESK_UNLOCK_ERR_FAILED,
              "UnlockError::Failed 必须等于 NYCDESK_UNLOCK_ERR_FAILED");

std::atomic<std::int64_t> g_next_texture_token{1};

void EmitEvent(const std::shared_ptr<State>& state, int32_t kind, const uint8_t* payload,
               uint32_t len) noexcept {
  NycdeskEventCallback callback = nullptr;
  void* ctx = nullptr;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->accepting_callbacks) {
      return;
    }
    callback = state->event_callback;
    ctx = state->event_ctx;
  }
  if (callback != nullptr) {
    callback(ctx, kind, payload, len);
  }
}

// 帧级失败上报：只报「原因变化」。
// 为什么去重：60 fps 下每帧一条会把事件通道刷成噪声，而 UI 真正需要的是「现在为什么是
// 黑屏」。成功落帧时会把原因清零（见 OnRendererFrameReady），所以同一原因再次出现仍会上报。
void ReportFrameFailure(const std::shared_ptr<State>& state, void* renderer, std::uint16_t frame_width,
                        std::uint16_t frame_height) noexcept {
  const int32_t reason = nycdesk::ffi_platform::RendererLastFrameFailure(renderer);
  if (reason == NYCDESK_FRAME_REASON_NONE) {
    return;  // 渲染器没记到原因：拿不到原因的失败报给 UI 也只是噪音
  }
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->frame_failure_reason == reason) {
      return;
    }
    state->frame_failure_reason = reason;
    // 只写 payload，不动 frame_width/height：那两个字段的语义是「最近一次**成功**落帧的
    // 真实尺寸」，被失败帧覆盖会让上层按一个从没显示过的尺寸去重建纹理。
    // payload 的宽高是 uint32，必须先落成 uint32 再拷：直接把 uint16 拷进半个字会让
    // 另外两个字节留着上一帧的残值，Dart 侧读出天文数字。
    const std::uint32_t failed_width = frame_width;
    const std::uint32_t failed_height = frame_height;
    std::memcpy(state->frame_failed_payload.data(), &reason, sizeof(reason));
    std::memcpy(state->frame_failed_payload.data() + 4, &failed_width, sizeof(failed_width));
    std::memcpy(state->frame_failed_payload.data() + 8, &failed_height, sizeof(failed_height));
  }
  EmitEvent(state, NYCDESK_EVENT_FRAME_FAILED, state->frame_failed_payload.data(),
            static_cast<std::uint32_t>(state->frame_failed_payload.size()));
}

// 调用方**已经持有** state->mutex 时用这一份。
//
// 为什么必须有它：SetError 会再锁同一把 std::mutex，而 std::mutex 不是递归锁 ——
// 重入是未定义行为，MSVC 抛 std::system_error(EDEADLK) 被上层 catch(...) 兜成
// NYCDESK_ERR_INTERNAL(-6)，MinGW/g++ 则直接永久挂死。所以「持锁路径」和「不持锁路径」
// 从这里起分成两个函数，函数名本身就是调用约束。
void SetErrorLocked(const std::shared_ptr<State>& state, int32_t code, const char* message) {
  state->last_error_code = code;
  state->last_error = (message == nullptr) ? "" : message;
  // 失败一定把「已建立」按回 0：一次握手失败之后，壳不能还看到上一次的成功值。
  state->session_established.store(false);
}

void SetError(const std::shared_ptr<State>& state, int32_t code, const char* message) {
  std::lock_guard<std::mutex> lock(state->mutex);
  SetErrorLocked(state, code, message);
}

int32_t Fail(const std::shared_ptr<State>& state, int32_t code, const char* message) {
  SetError(state, code, message);
  EmitEvent(state, NYCDESK_EVENT_FAILED, reinterpret_cast<const uint8_t*>(message),
            static_cast<uint32_t>((message == nullptr) ? 0u : std::strlen(message)));
  return code;
}

// 读一个环境变量（ASCII）。未设置时返回空串（= 调用方走默认）。
//
// Windows 上不用 std::getenv：MSVC 在 /W4 /WX 下把它判成 C4996，而这一层只跑在 Windows 上，
// 直接用 Win32 API 既没有告警，也不受 CRT 宽窄字符设置影响。Linux 上没有这个问题，
// 用标准库即可（同一语义、同一处调用点）。
std::string ReadEnvString(const char* name) noexcept {
#if !defined(_WIN32)
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
#else
  const DWORD length = ::GetEnvironmentVariableA(name, nullptr, 0);
  if (length == 0) {
    return std::string();
  }
  std::string value(length, '\0');
  const DWORD written = ::GetEnvironmentVariableA(name, &value[0], length);
  if (written == 0 || written >= length) {
    return std::string();
  }
  value.resize(written);
  return value;
#endif
}

bool ValidHost(const char* host) noexcept {
  // Endpoint::host 是 char[64]；超出会被 CopyText 截断成错误地址，必须在入口拒绝。
  constexpr std::size_t kEndpointHostCapacity = sizeof(nycdesk::transport::Endpoint::host);
  return host != nullptr && host[0] != '\0' && std::strlen(host) < kEndpointHostCapacity;
}

// 锁定态的直送：把 Raw Input 的位移原样变成 session.input 推给发送队列，其余一律丢弃。
// 调用方在 forward_relative 打开时不再把事件交给 Dart 回调 —— 同一事件走两条通道
// 就是双份输入，而这正是锁定态最容易出的故障。
void ForwardRelative(State* state, const LocalInputEvent& event) noexcept {
  using nycdesk::protocol::InputKind;
  switch (event.kind) {
    case InputKind::MouseMove: {
      if (event.dx == 0 && event.dy == 0) {
        return;  // 没有位移就没有可送的东西（Raw Input 会报零位移帧）
      }
      std::shared_ptr<nycdesk::session::InputInjector> injector;
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (!state->session_running.load() || state->injector == nullptr) {
          return;  // 没有会话：丢掉比堆队列好，锁定态本来就是秒级操作
        }
        injector = state->injector;
      }
      nycdesk::protocol::Input input{};
      input.kind = InputKind::MouseMove;
      input.dx = event.dx;
      input.dy = event.dy;
      // x_norm/y_norm 留 0：dx/dy 非 0 时被控端按相对位移处理（input_pipeline.cpp:234），
      // 带上归一坐标反而会让人误以为这是绝对定位事件。
      injector->Push(std::move(input));
      return;
    }
    case InputKind::MouseButton:
    case InputKind::MouseWheel:
      // 按键与滚轮继续走 Flutter 指针路径：锁定态下光标被夹在视频区内，Flutter 的
      // 指针事件照样给出点击/滚轮；Raw Input 这边再送就是双份。
      return;
    default:
      // 键盘（Key / ReleaseAll）：一律丢弃。键盘走 KeyboardForwarder（修饰键跟踪、
      // 失焦补 up、R-05 长按补发），sink 再送一遍就是双份按键。
      return;
  }
}

void InputSink(void* ctx, const LocalInputEvent& event) noexcept {
  auto* state = static_cast<State*>(ctx);
  if (state == nullptr) {
    return;
  }
  if (state->forward_relative.load()) {
    // 锁定态下 sink 的事件全部由直送路径消费（移动直送、其余有意丢弃）：
    // 再走 Dart 回调就是同一事件两条通道。
    ForwardRelative(state, event);
    return;
  }
  NycdeskInputCallback callback = nullptr;
  void* callback_ctx = nullptr;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->accepting_callbacks) {
      return;
    }
    callback = state->input_callback;
    callback_ctx = state->input_ctx;
  }
  if (callback == nullptr) {
    return;
  }
  NycdeskInputEvent out{};
  out.kind = static_cast<int32_t>(event.kind);
  out.x_norm = event.x_norm;
  out.y_norm = event.y_norm;
  out.dx = event.dx;
  out.dy = event.dy;
  out.button = static_cast<int32_t>(event.button);
  out.down = event.down ? 1 : 0;
  out.wheel = static_cast<int32_t>(event.wheel);
  out.scan_code = event.scan_code;
  out.modifiers = event.modifiers;
  out.timestamp_us = event.timestamp_us;
  callback(callback_ctx, &out);
}

// 渲染器由 win_media 用 new 分配，必须走它的 C 入口销毁（跨模块 CRT）。
void DestroyRendererHandle(VideoRenderer* renderer) noexcept {
  if (renderer == nullptr) {
    return;
  }
  renderer->Shutdown();  // 幂等
  nycdesk::ffi_platform::DestroyRendererForTexture(renderer);
}

using RendererHandle = std::shared_ptr<VideoRenderer>;

RendererHandle MakeRendererHandle(std::int64_t token) {
  return RendererHandle(static_cast<VideoRenderer*>(nycdesk::ffi_platform::CreateRendererForTexture(token)),
                        DestroyRendererHandle);
}

void ReleaseTexture(State* state) noexcept {
  if (state->renderer == nullptr) {
    return;
  }
  // 先摘掉落帧回调再释放：纹理已经交给引擎注销，此时再发 FRAME_READY 只会让 Dart 去
  // markFrame 一个已不存在的纹理。
  nycdesk::ffi_platform::SetRendererFrameReadyCallback(state->renderer.get(), nullptr, nullptr);
  state->frame_event_ctx.reset();
  // reset 只释放本实例持有的引用；会话线程若已复制一份，析构会延后到那份结束。
  state->renderer.reset();
  state->texture_token = 0;
  state->frame_width = 0;
  state->frame_height = 0;
  state->texture_width = 0;
  state->texture_height = 0;
  state->frame_failure_reason = NYCDESK_FRAME_REASON_NONE;
}

void ReleaseInput(State* state) noexcept {
  std::shared_ptr<LocalInputSource> source;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    source.swap(state->input);
  }
  if (source == nullptr) {
    return;
  }
  // Stop/ReleaseAll 会经 sink 回调，必须在锁外调用（回调要同一把锁）。
  source->Stop();
  source->ReleaseAll();
}

void FinishSession(const std::shared_ptr<State>& state) noexcept {
  std::shared_ptr<nycdesk::session::RecordingControl> recording_control;
  bool had_recording = false;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->session_finished = true;
    state->session_running.store(false);
    state->session_tls = false;
    // 会话收尾：擦掉可能还在 UnlockClient 里的口令并清空快照（会话已死，残留只会在
    // 内存里多留一份明文；新会话会从零开始）。
    if (state->unlock != nullptr) {
      state->unlock->Reset();
    }
    ResetUnlockRequestStateLocked(state.get());
    // v1.37 桌面端录像：断开/会话结束把两路录制器摘掉（状态回 idle，path/message 清空），
    // 旧录制器的析构在锁外收尾（RunVideoClient 退出前已 Shutdown，通常已无写线程在跑）。
    if (state->recording_control != nullptr) {
      recording_control = std::move(state->recording_control);
      // 新会话/断开重置按契约发全零 payload（idle）；真实值读快照（已回到全零）。
      state->recording_state_payload[0].fill(0);
      state->recording_state_payload[1].fill(0);
      had_recording = true;
    }
    // 这里**不**清「已建立」：成功跑完的会话要留下「这次握手真的成了」这条结果，
    // 否则一次性会话（RunClient 返回 Ok 即收尾）在壳读到之前就把值抹掉了。
    // 失败由 SetError 清零，显式断开由 nycdesk_disconnect 清零，新会话开始时也清零。
  }
  recording_control.reset();
  if (had_recording) {
    // 回调里的 weak_ptr<RecordingControl> 在 reset 后已失效，不会再改写这里的 payload；
    // 用局部全零缓冲发两条重置事件（kind=0/1 均 idle），不受旧录制器收尾事件影响。
    const std::array<std::uint8_t, 8> reset_payload{};
    EmitEvent(state, NYCDESK_EVENT_RECORDING_STATE, reset_payload.data(),
              static_cast<std::uint32_t>(reset_payload.size()));
    EmitEvent(state, NYCDESK_EVENT_RECORDING_STATE, reset_payload.data(),
              static_cast<std::uint32_t>(reset_payload.size()));
  }
  state->session_done.notify_all();
}

// 会话线程在 RunClient 之前跑一次的准备步骤（v1.21：信令解析）。
//
// 为什么放在会话线程里而不是入口函数里：解析要 dial（5s）+ lookup，放在入口就是
// 阻塞 Flutter 的 UI 线程。为什么不让调用方先解析再调 connect：那会把"解析结果怎么
// 变成会话配置"这一段复制到每个壳里，而这一段正是最容易漏（漏了 session pin 就等于
// 没校验被控端身份）。
//
// 失败时由 prepare 自己写 last_error 与 FAILED 事件（它知道卡在哪一跳），worker 直接收尾。
using SessionPrepare = std::function<Status(nycdesk::session::ClientConfig*)>;

// 老签名 nycdesk_connect* 的明文路径：默认拒绝，只有显式开发请求才放行。
//
// 为什么连"警告"都不够：这些导出是公开 ABI，第三方嵌入者调一次就得到明文媒体与键鼠；
// 此前只有一行 stderr，调用方/用户都看不见。加密不是可选项，明文必须是一次显式请求。
bool PlaintextExportsAllowed() {
  return ReadEnvString("NYCDESK_ALLOW_PLAINTEXT") == "1";
}

// peer_pin 为空 = 明文会话（老签名 nycdesk_connect* 的兼容路径；现在还要过上面的闸门）；
// 非空 = 会话通道 TLS，pin 必须与宿主启动时打印的 spki_pin 一致。
int32_t StartClientSession(const std::shared_ptr<State>& state, const char* host, uint16_t port,
                           const char* code, uint32_t messages, uint32_t timeout_ms, bool persistent,
                           const char* peer_pin, bool tls_requested,
                           SessionPrepare prepare = nullptr) {
  if (!ValidHost(host) || port == 0) {
    return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的主机地址或端口");
  }
  // 明文闸门放在改动 running 状态之前：被拒的调用不该留下一个"会话在跑"的假象。
  const bool plaintext_requested =
      !tls_requested && (peer_pin == nullptr || peer_pin[0] == '\0');
  if (plaintext_requested && !PlaintextExportsAllowed()) {
    return Fail(state, NYCDESK_ERR_UNSUPPORTED,
                "会话通道明文导出已停用：请改用 nycdesk_connect_tls / "
                "nycdesk_connect_persistent_tls；仅开发/联调可显式设 "
                "NYCDESK_ALLOW_PLAINTEXT=1");
  }
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->session.joinable() && !state->session_finished) {
      // 持锁路径：必须用 SetErrorLocked，SetError 会在这把非递归锁上重入（见其注释）。
      SetErrorLocked(state, NYCDESK_ERR_ALREADY_RUNNING, "会话线程已在运行");
      return NYCDESK_ERR_ALREADY_RUNNING;
    }
  }
  {
    std::unique_lock<std::mutex> lock(state->mutex);
    if (state->session.joinable()) {
      lock.unlock();
      state->session.join();
      lock.lock();
    }
    state->session_finished = false;
    state->session_running.store(true);
    state->session_established.store(false);
    state->cancel_requested.store(false);
    state->session_tls = false;
    // 新会话必须清掉上一次的失败码，否则“失败后重试成功”会被旧错误码判成失败。
    state->last_error_code = NYCDESK_OK;
    state->last_error.clear();
    // 帧级原因同理：上一轮的「设备丢失」不能继续显示在新会话的画面上。
    state->frame_failure_reason = NYCDESK_FRAME_REASON_NONE;
  }

  nycdesk::session::ClientConfig config;
  nycdesk::CopyTextTruncated(config.endpoint.host, sizeof(config.endpoint.host), host);
  config.endpoint.port = port;
  // 常驻会话的取消检查点：nycdesk_disconnect 置位后主循环下一拍退出并走 Bye/关通道
  // 收尾，worker 线程才会结束；否则不限时的 receive_sec 让 RunClient 永不返回，
  // 断开后重连恒报 ALREADY_RUNNING（NYCD-396）。
  config.cancel = &state->cancel_requested;
  // 会话通道默认 TLS：只有调用方显式走老签名（无 pin）时才降级为明文，并且
  // DialSession 会打 session_tls=off + stderr 告警 —— 降级不允许静默。
  //
  // v1.19（方案 §P1）：**pin 为空不再等于明文**。走 TLS 入口（tls_requested）时 pin 可以
  // 是空的，那时身份由配对码（SRP-6a）承担；「pin 空 + 码空」在入口处就被拒了。
  if (tls_requested || (peer_pin != nullptr && peer_pin[0] != '\0')) {
    config.tls.enabled = true;
    config.tls.peer_spki_pin_sha256_hex = peer_pin == nullptr ? std::string() : std::string(peer_pin);
    config.tls.srp_authenticates = code != nullptr && code[0] != '\0';
  } else {
    config.tls.enabled = false;
  }
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->configured_pin = config.tls.peer_spki_pin_sha256_hex;
    state->peer_pin.clear();  // 新一轮会话：上一次的对端指纹不许留在快照里
    // v1.36：远程解锁的明文门禁读这一位（与 config.tls.enabled 同源，不靠调用方自觉）。
    state->session_tls = config.tls.enabled;
  }
  config.count = (messages == 0) ? 1u : messages;
  // 0 = 与建立预算同一个数：会话既然有这么长去建立，就给它这么长去跑完这一轮（NYCD-250）。
  config.timeout_ms = (timeout_ms == 0) ? config.budget.total_ms : timeout_ms;
  // 桌面常驻会话必须进入 RunClient 的视频接收分支（frames>0 或 receive_sec>0）。
  // persistent 表示会话一直运行到用户断开/链路失败；timeout_ms 只负责连接与握手预算，
  // 不能同时充当会话寿命。只有显式设置 NYCDESK_RECEIVE_SEC（1 秒至 24 小时）才限时。
  // 未设置或设置无效时使用 kUnlimitedReceiveSec，不限时；一次性 connect/connect_ex
  // 仍保留原有 count/messages 语义。
  if (persistent) {
    config.receive_sec = nycdesk::session::ResolveReceiveSec(
        nycdesk::session::ParseReceiveSecSetting(ReadEnvString("NYCDESK_RECEIVE_SEC")));
    // 常驻会话挂输入注入队列：UI 线程 nd_send_input → 队列 → 会话线程泵出发送。
    auto injector = std::make_shared<nycdesk::session::InputInjector>();
    config.injector = injector;
    // v1.12：切屏请求通道。初始没有待发请求（0 = 主屏 = 被控端默认目标），
    // 只有 UI 显式选了另一块屏才会真的发一条 session.start。
    auto display_target = std::make_shared<nycdesk::session::DisplayTarget>(0);
    // 连接后第一拍就发一条 session.start(display_id=0)：被控端收到后会把**自己的**屏表
    // 回过来（schema_rev 10）。这是直连路径取屏表的唯一途径 —— 屏表原先只挂在信令上，
    // 而桌面壳不经信令。单屏主机收到的是空表，线上只多这一条消息。
    display_target->Set(0);
    config.display_target = display_target;
    // v1.20 摄像头：请求通道挂在常驻会话上。初始**没有**待发请求 —— 起流是用户
    // 按下按钮才发生的事，会话建立不等于同意被看。
    auto camera_control = std::make_shared<nycdesk::session::CameraControl>();
    config.camera_control = camera_control;
    // 画面开关（schema_rev 36，NYCD-433 任务 B）：会话页「远程桌面」lane 的开关通道。
    auto video_enable_control = std::make_shared<nycdesk::session::VideoEnableControl>();
    config.video_enable_control = video_enable_control;
    // v1.22 声音与静音（schema_rev 29）：两个请求通道 + 一个播放后端。
    // 播放后端在这里建、**不**在这里打开设备 —— 设备要等对端回 streaming 才开
    // （没按"听声音"之前不碰用户的音频设备）。
    std::shared_ptr<nycdesk::session::AudioControl> audio_control =
        std::make_shared<nycdesk::session::AudioControl>();
    std::shared_ptr<nycdesk::session::HostAudioControl> host_audio_control =
        std::make_shared<nycdesk::session::HostAudioControl>();
    config.audio_control = audio_control;
    config.host_audio_control = host_audio_control;
    // v1.32 隐私屏：请求通道挂在常驻会话上。初始没有待发请求 —— 遮罩是用户按按钮才发生的事。
    std::shared_ptr<nycdesk::session::PrivacyScreenClient> privacy_screen =
        std::make_shared<nycdesk::session::PrivacyScreenClient>();
    config.privacy_screen_control = privacy_screen;
    // v1.34 锁屏远端：请求通道挂在常驻会话上。初始没有待发请求 —— 锁屏要用户二次确认后才发。
    std::shared_ptr<nycdesk::session::LockScreenClient> lock_screen =
        std::make_shared<nycdesk::session::LockScreenClient>();
    config.lock_screen_control = lock_screen;
    // v1.35 解锁服务：请求通道挂在常驻会话上。初始没有待发请求 —— 查询在打开面板时发，
    // 启停要用户二次确认后才发。
    std::shared_ptr<nycdesk::session::UnlockServiceClient> unlock_service =
        std::make_shared<nycdesk::session::UnlockServiceClient>();
    config.unlock_service_control = unlock_service;
    // v1.36 远程解锁：请求通道挂在常驻会话上。初始没有待发请求 —— 口令只在用户输入后
    // 才入队；口令的擦除由 UnlockClient 与 SendUnlock 各自负责。
    std::shared_ptr<nycdesk::session::UnlockClient> unlock_control =
        std::make_shared<nycdesk::session::UnlockClient>();
    config.unlock_control = unlock_control;
    // v1.37 桌面端录像：两路录制器（桌面/摄像头压缩帧旁路），初始 idle。
    std::shared_ptr<nycdesk::session::RecordingControl> recording_control =
        std::make_shared<nycdesk::session::RecordingControl>();
    config.recording_control = recording_control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (state->audio_playback == nullptr) {
        nycdesk::media::AudioPlaybackBackend* raw_playback = nullptr;
        const nycdesk::Status created =
            nycdesk::media::CreateAudioPlaybackBackend(&raw_playback);
        if (!nycdesk::IsOk(created) || raw_playback == nullptr) {
          // Linux 桌面壳就是这条路：界面显示"本端不支持播放"，而不是按下去毫无反应。
          std::printf("audio_playout backend ok=0 reason=%s\n", nycdesk::StatusName(created));
          std::fflush(stdout);
        } else {
          state->audio_playback.reset(raw_playback);
        }
      }
      config.audio_playback = state->audio_playback.get();
    }
    std::lock_guard<std::mutex> lock(state->mutex);
    state->injector = std::move(injector);
    state->display_target = std::move(display_target);
    state->camera_control = std::move(camera_control);
    // 新一轮会话：上一轮的摄像头状态不能残留（否则界面会在没起流时显示"正在看"）。
    state->camera_state = NYCDESK_CAMERA_STATE_OFF;
    state->camera_message.clear();
    state->camera_frames = 0;
    state->camera_stream_width = 0;
    state->camera_stream_height = 0;
    state->camera_stream_fps = 0;
    state->camera_occluded = false;
    state->audio_control = std::move(audio_control);
    state->host_audio_control = std::move(host_audio_control);
    state->video_enable_control = std::move(video_enable_control);
    // 新一轮会话：上一轮的声音/静音状态不能残留（否则按钮会显示上一场的"正在播放"）。
    // have_state 归零是刻意的：新会话里还没收到被控端的真实静音状态，界面必须显示"未知"。
    state->audio_state = NYCDESK_AUDIO_STATE_OFF;
    state->audio_error = NYCDESK_AUDIO_ERR_NONE;
    state->audio_message.clear();
    state->host_audio_have_state = 0;
    state->host_audio_ok = 0;
    state->host_audio_muted = 0;
    state->host_audio_error = NYCDESK_HOST_AUDIO_ERR_NONE;
    state->host_audio_message.clear();
    state->privacy_screen = std::move(privacy_screen);
    // 新一轮会话：上一轮的隐私屏状态不能残留（宿主在会话结束时已经撤掉遮罩）。
    state->privacy_have_state = 0;
    state->privacy_ok = 0;
    state->privacy_enabled = 0;
    state->privacy_capture_excluded = 0;
    state->privacy_input_blocked = 0;
    state->privacy_error = NYCDESK_PRIVACY_ERR_NONE;
    state->privacy_seq = 0;
    state->privacy_pending = 0;
    state->privacy_message.clear();
    state->lock_screen = std::move(lock_screen);
    // 新一轮会话：上一轮的锁屏状态不能残留（宿主在会话结束时已经撤掉锁屏画面共享）。
    ResetLockScreenStateLocked(state.get());
    state->unlock_service = std::move(unlock_service);
    // 新一轮会话：上一轮的解锁服务状态不能残留（SCM 真值要重新查）。
    ResetUnlockServiceStateLocked(state.get());
    state->unlock = std::move(unlock_control);
    // 新一轮会话：上一轮的解锁结论/seq 不能残留（新会话 seq 从 1 重新数）。
    ResetUnlockRequestStateLocked(state.get());
    state->recording_control = std::move(recording_control);
    // 新会话重置按契约发全零 payload（idle）；两路各一条事件（见下面的 EmitEvent）。
    state->recording_state_payload[0].fill(0);
    state->recording_state_payload[1].fill(0);
  } else {
    // 一次性会话（connect/connect_ex）绝不挂输入队列，CLI 行为保持原样。
    std::lock_guard<std::mutex> lock(state->mutex);
    state->injector.reset();
    state->display_target.reset();
    state->camera_control.reset();
    state->audio_control.reset();
    state->host_audio_control.reset();
    state->video_enable_control.reset();
    state->privacy_screen.reset();
    state->lock_screen.reset();
    ResetLockScreenStateLocked(state.get());
    state->unlock_service.reset();
    ResetUnlockServiceStateLocked(state.get());
    state->unlock.reset();
    ResetUnlockRequestStateLocked(state.get());
    state->recording_control.reset();
    state->selected_display = 0;
  }
  if (persistent) {
    // 新会话的锁相关水位已清零：发一条全零 LOCK_STATE 事件让界面清掉自己的去重水位
    // （宿主重启后 seq 从 1 重新开始，界面按「不重复」去重会把新实例的第一条当成重复丢掉）。
    // 必须在锁外发：EmitEvent 自己要拿 state->mutex。
    EmitEvent(state, NYCDESK_EVENT_LOCK_STATE, state->lock_state_payload.data(),
              static_cast<std::uint32_t>(state->lock_state_payload.size()));
    // 解锁服务的 seq 水位同样随新会话清零：发一条全零快照让界面清掉自己的 seq 水位。
    EmitEvent(state, NYCDESK_EVENT_UNLOCK_SERVICE_STATE, state->unlock_state_payload.data(),
              static_cast<std::uint32_t>(state->unlock_state_payload.size()));
    // 远程解锁的 seq 水位同样随新会话清零（全零 = 新会话，控制器据此重置次数与锁态）。
    EmitEvent(state, NYCDESK_EVENT_UNLOCK_STATE, state->unlock_ack_payload.data(),
              static_cast<std::uint32_t>(state->unlock_ack_payload.size()));
    // v1.37 桌面端录像：把两路录制器接到事件出口（状态转换 → RECORDING_STATE），
    // 并发一条新会话重置事件（kind=0/1，state=idle）。
    {
      std::shared_ptr<nycdesk::session::RecordingControl> recording;
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        recording = state->recording_control;
      }
      if (recording != nullptr) {
        const std::weak_ptr<State> weak_owner = state;
        const std::weak_ptr<nycdesk::session::RecordingControl> weak_control = recording;
        for (int32_t kind = 0; kind < 2; ++kind) {
          const std::shared_ptr<nycdesk::media::H264Recorder> recorder = recording->recorder(kind);
          if (recorder == nullptr) {
            continue;
          }
          recorder->SetStateCallback(
              [weak_owner, weak_control, kind](nycdesk::media::RecordingState recording_state) {
                const std::shared_ptr<State> owner = weak_owner.lock();
                const std::shared_ptr<nycdesk::session::RecordingControl> control =
                    weak_control.lock();
                if (!owner || !control) {
                  return;
                }
                std::array<std::uint8_t, 8> payload{};
                {
                  std::lock_guard<std::mutex> lock(owner->mutex);
                  if (owner->recording_control != control) {
                    return;  // 旧会话/已断开：不许把重置后的状态改回去
                  }
                  SetRecordingPayloadLocked(owner.get(), kind,
                                            static_cast<int32_t>(recording_state));
                  const std::size_t slot = kind == NYCDESK_RECORD_KIND_CAMERA ? 1u : 0u;
                  payload = owner->recording_state_payload[slot];
                }
                // 锁内已拷成局部副本：并发回调（Stop→finalizing 与写线程 Finish→idle）
                // 再写共享缓冲也不会与 EmitEvent 的读取构成数据竞争。
                EmitEvent(owner, NYCDESK_EVENT_RECORDING_STATE, payload.data(),
                          static_cast<std::uint32_t>(payload.size()));
              });
        }
      }
    }
    const std::array<std::uint8_t, 8> reset_payload{};
    EmitEvent(state, NYCDESK_EVENT_RECORDING_STATE, reset_payload.data(),
              static_cast<std::uint32_t>(reset_payload.size()));
    EmitEvent(state, NYCDESK_EVENT_RECORDING_STATE, reset_payload.data(),
              static_cast<std::uint32_t>(reset_payload.size()));
  }
  if (code != nullptr) {
    config.srp_code = code;
  }

  // 把会话解码帧送进纹理渲染器：只有桌面壳先创建了纹理才有 renderer。
  // weak_ptr 避免回调延长实例生命周期；shared_ptr<renderer> 拷贝保证 Present
  // 期间即使 UI 线程 release 纹理也不会 use-after-free。
  const std::weak_ptr<State> weak_state = state;
  config.on_decoded_frame = [weak_state](const nycdesk::media::DecodedFrame& decoded) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner || decoded.data == nullptr || decoded.width == 0 || decoded.height == 0) {
      return;
    }
    RendererHandle renderer;
    {
      std::lock_guard<std::mutex> lock(owner->mutex);
      renderer = owner->renderer;
    }
    if (!renderer) {
      // 没有纹理：静默跳过，不额外占满日志。
      return;
    }
    nycdesk::media::FrameBuffer frame{};
    frame.data = const_cast<std::uint8_t*>(decoded.data);  // PresentNv12 只读
    frame.size = decoded.size;
    frame.width = decoded.width;
    frame.height = decoded.height;
    frame.stride = decoded.stride;
    frame.format = decoded.format;
    frame.timestamp_us = decoded.pts_us;
    // 不在这里造 stride/格式：直接复用 decoder 的输出；Present 内部会校验，
    // 并在成功写完共享纹理后触发 FrameReadyCallback → FRAME_READY。
    const Status presented = renderer->Present(frame);
    if (!IsOk(presented)) {
      ReportFrameFailure(owner, renderer.get(), frame.width, frame.height);
    }
  };

  // 摄像头状态：对端的 session.camera_state 是**唯一**真相（denied / error / streaming
  // 都由被控端判定），这里只搬运，不自己推断状态。
  config.on_camera_state = [weak_state](const nycdesk::protocol::CameraState& camera) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    int32_t ffi_state = NYCDESK_CAMERA_STATE_STARTING;
    switch (camera.state) {
      case nycdesk::protocol::CameraStreamState::Streaming:
        ffi_state = NYCDESK_CAMERA_STATE_STREAMING;
        break;
      case nycdesk::protocol::CameraStreamState::Stopped:
        ffi_state = NYCDESK_CAMERA_STATE_OFF;
        break;
      case nycdesk::protocol::CameraStreamState::Denied:
        ffi_state = NYCDESK_CAMERA_STATE_DENIED;
        break;
      case nycdesk::protocol::CameraStreamState::Error:
        ffi_state = NYCDESK_CAMERA_STATE_ERROR;
        break;
      case nycdesk::protocol::CameraStreamState::Starting:
      default:
        ffi_state = NYCDESK_CAMERA_STATE_STARTING;
        break;
    }
    {
      std::lock_guard<std::mutex> lock(owner->mutex);
      owner->camera_state = ffi_state;
      owner->camera_message = camera.message;
      owner->camera_occluded = camera.occluded;
      if (ffi_state == NYCDESK_CAMERA_STATE_STREAMING) {
        owner->camera_stream_width = camera.width;
        owner->camera_stream_height = camera.height;
        owner->camera_stream_fps = camera.fps;
      }
      std::memcpy(owner->camera_state_payload.data(), &ffi_state, sizeof(ffi_state));
    }
    EmitEvent(owner, NYCDESK_EVENT_CAMERA_STATE, owner->camera_state_payload.data(),
              static_cast<std::uint32_t>(owner->camera_state_payload.size()));
  };

  // 声音状态（v1.22）：以 audio_control 的快照为唯一真相。客户端已经把"本机播放设备
  // 打不开"盖在对端 streaming 之上（common/session/audio_client），这里读同一个快照，
  // 界面与日志就不可能各说一套。
  config.on_audio_state = [weak_state](const nycdesk::protocol::AudioState&) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    int32_t ffi_state = NYCDESK_AUDIO_STATE_OFF;
    int32_t ffi_error = NYCDESK_AUDIO_ERR_NONE;
    {
      std::lock_guard<std::mutex> lock(owner->mutex);
      const nycdesk::session::AudioControl::Snapshot snapshot =
          owner->audio_control != nullptr ? owner->audio_control->snapshot()
                                          : nycdesk::session::AudioControl::Snapshot{};
      ffi_state = FfiAudioState(snapshot.state);
      ffi_error = FfiAudioError(snapshot.error_code);
      owner->audio_state = ffi_state;
      owner->audio_error = ffi_error;
      owner->audio_message = snapshot.message;
      std::memcpy(owner->audio_state_payload.data(), &ffi_state, sizeof(ffi_state));
      std::memcpy(owner->audio_state_payload.data() + sizeof(ffi_state), &ffi_error,
                  sizeof(ffi_error));
    }
    EmitEvent(owner, NYCDESK_EVENT_AUDIO_STATE, owner->audio_state_payload.data(),
              static_cast<std::uint32_t>(owner->audio_state_payload.size()));
  };

  // 被控端外放静音的真值（v1.22）：★ 按钮只跟这条走，不做乐观置位。
  config.on_host_audio_state = [weak_state](const nycdesk::protocol::HostAudioState&) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    int32_t ok = 0;
    int32_t muted = 0;
    {
      std::lock_guard<std::mutex> lock(owner->mutex);
      const nycdesk::session::HostAudioControl::Snapshot snapshot =
          owner->host_audio_control != nullptr ? owner->host_audio_control->snapshot()
                                               : nycdesk::session::HostAudioControl::Snapshot{};
      owner->host_audio_have_state = snapshot.have_state ? 1 : 0;
      owner->host_audio_ok = snapshot.ok ? 1 : 0;
      owner->host_audio_muted = snapshot.muted ? 1 : 0;
      owner->host_audio_error = FfiHostAudioError(snapshot.error_code);
      owner->host_audio_message = snapshot.message;
      ok = owner->host_audio_ok;
      muted = owner->host_audio_muted;
      std::memcpy(owner->host_audio_state_payload.data(), &ok, sizeof(ok));
      std::memcpy(owner->host_audio_state_payload.data() + sizeof(ok), &muted, sizeof(muted));
    }
    EmitEvent(owner, NYCDESK_EVENT_HOST_AUDIO_STATE, owner->host_audio_state_payload.data(),
              static_cast<std::uint32_t>(owner->host_audio_state_payload.size()));
  };

  // 隐私屏的实际状态（v1.32）：以 PrivacyScreenClient 的快照为唯一真相。降级
  // （enabled=1, capture_excluded=0）必须原样交给界面，不能折叠成成功或失败。
  config.on_privacy_screen_ack = [weak_state](const nycdesk::protocol::PrivacyScreenAck&) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    int32_t ok = 0;
    int32_t enabled = 0;
    int32_t capture_excluded = 0;
    {
      std::lock_guard<std::mutex> lock(owner->mutex);
      const nycdesk::session::PrivacyScreenClient::Snapshot snapshot =
          owner->privacy_screen != nullptr ? owner->privacy_screen->snapshot()
                                           : nycdesk::session::PrivacyScreenClient::Snapshot{};
      owner->privacy_have_state = snapshot.have_state ? 1 : 0;
      owner->privacy_ok = snapshot.ok ? 1 : 0;
      owner->privacy_enabled = snapshot.enabled ? 1 : 0;
      owner->privacy_capture_excluded = snapshot.capture_excluded ? 1 : 0;
      owner->privacy_input_blocked = snapshot.input_blocked ? 1 : 0;
      owner->privacy_error = FfiPrivacyError(snapshot.error_code);
      owner->privacy_seq = snapshot.seq;
      owner->privacy_pending = snapshot.pending ? 1 : 0;
      owner->privacy_message = snapshot.message;
      ok = owner->privacy_ok;
      enabled = owner->privacy_enabled;
      capture_excluded = owner->privacy_capture_excluded;
      std::memcpy(owner->privacy_state_payload.data(), &ok, sizeof(ok));
      std::memcpy(owner->privacy_state_payload.data() + sizeof(ok), &enabled, sizeof(enabled));
      std::memcpy(owner->privacy_state_payload.data() + sizeof(ok) + sizeof(enabled),
                  &capture_excluded, sizeof(capture_excluded));
    }
    EmitEvent(owner, NYCDESK_EVENT_PRIVACY_SCREEN_STATE, owner->privacy_state_payload.data(),
              static_cast<std::uint32_t>(owner->privacy_state_payload.size()));
  };

  // 锁屏远端（v1.34）：以 LockScreenClient 的快照为唯一真相。ack 与 lock_state /
  // lock_share_state 分开两条事件：界面要分开知道「锁屏成没成」和「画面共享为什么没起来」。
  config.on_lock_screen_ack = [weak_state](const nycdesk::protocol::LockScreenAck&) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    int32_t ok = 0;
    int32_t lock_error = 0;
    std::uint32_t seq = 0;
    {
      std::lock_guard<std::mutex> lock(owner->mutex);
      const nycdesk::session::LockScreenClient::Snapshot snapshot =
          owner->lock_screen != nullptr ? owner->lock_screen->snapshot()
                                        : nycdesk::session::LockScreenClient::Snapshot{};
      owner->lock_have_state = snapshot.have_state ? 1 : 0;
      owner->lock_ok = snapshot.ok ? 1 : 0;
      owner->lock_locked = snapshot.locked ? 1 : 0;
      owner->lock_error = static_cast<int32_t>(snapshot.lock_error);
      owner->lock_error_code = FfiLockError(snapshot.error_code);
      owner->lock_seq = snapshot.seq;
      owner->lock_pending = snapshot.pending ? 1 : 0;
      owner->lock_message = snapshot.message;
      ok = owner->lock_ok;
      lock_error = owner->lock_error;
      seq = owner->lock_seq;
      std::memcpy(owner->lock_ack_payload.data(), &ok, sizeof(ok));
      std::memcpy(owner->lock_ack_payload.data() + sizeof(ok), &lock_error, sizeof(lock_error));
      std::memcpy(owner->lock_ack_payload.data() + sizeof(ok) + sizeof(lock_error), &seq,
                  sizeof(seq));
    }
    EmitEvent(owner, NYCDESK_EVENT_LOCK_SCREEN_STATE, owner->lock_ack_payload.data(),
              static_cast<std::uint32_t>(owner->lock_ack_payload.size()));
  };
  config.on_lock_state = [weak_state](const nycdesk::protocol::LockState&) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    int32_t locked = 0;
    std::uint32_t seq = 0;
    {
      std::lock_guard<std::mutex> lock(owner->mutex);
      const nycdesk::session::LockScreenClient::Snapshot snapshot =
          owner->lock_screen != nullptr ? owner->lock_screen->snapshot()
                                        : nycdesk::session::LockScreenClient::Snapshot{};
      owner->lock_locked = snapshot.locked ? 1 : 0;
      owner->lock_have_lock_state = snapshot.have_lock_state ? 1 : 0;
      owner->lock_state_seq = snapshot.lock_state_seq;
      locked = owner->lock_locked;
      seq = owner->lock_state_seq;
      const int32_t kind = 0;
      std::memcpy(owner->lock_state_payload.data(), &kind, sizeof(kind));
      std::memcpy(owner->lock_state_payload.data() + sizeof(kind), &locked, sizeof(locked));
      std::memcpy(owner->lock_state_payload.data() + sizeof(kind) + sizeof(locked), &seq,
                  sizeof(seq));
    }
    EmitEvent(owner, NYCDESK_EVENT_LOCK_STATE, owner->lock_state_payload.data(),
              static_cast<std::uint32_t>(owner->lock_state_payload.size()));
  };
  config.on_lock_share_state = [weak_state](const nycdesk::protocol::LockShareState&) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    int32_t share_state = NYCDESK_LOCK_SHARE_STOPPED;
    std::uint32_t seq = 0;
    {
      std::lock_guard<std::mutex> lock(owner->mutex);
      const nycdesk::session::LockScreenClient::Snapshot snapshot =
          owner->lock_screen != nullptr ? owner->lock_screen->snapshot()
                                        : nycdesk::session::LockScreenClient::Snapshot{};
      owner->lock_share_state = FfiLockShareState(snapshot.lock_share_state);
      owner->lock_share_reason = FfiLockShareReason(snapshot.lock_share_reason);
      owner->lock_share_seq = snapshot.lock_share_seq;
      owner->lock_message = snapshot.lock_share_message;
      share_state = owner->lock_share_state;
      seq = owner->lock_share_seq;
      const int32_t kind = 1;
      std::memcpy(owner->lock_state_payload.data(), &kind, sizeof(kind));
      std::memcpy(owner->lock_state_payload.data() + sizeof(kind), &share_state,
                  sizeof(share_state));
      std::memcpy(owner->lock_state_payload.data() + sizeof(kind) + sizeof(share_state), &seq,
                  sizeof(seq));
    }
    EmitEvent(owner, NYCDESK_EVENT_LOCK_STATE, owner->lock_state_payload.data(),
              static_cast<std::uint32_t>(owner->lock_state_payload.size()));
  };

  // 解锁服务（v1.35）：以 UnlockServiceClient 的快照为唯一真相。get 与 set 共用一条
  // 回包；running 与 available 必须原样交出（服务在跑但无交互会话时不可解锁）。
  config.on_unlock_service_state = [weak_state](const nycdesk::protocol::UnlockServiceState&) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    int32_t running = 0;
    int32_t available = 0;
    std::uint32_t seq = 0;
    {
      std::lock_guard<std::mutex> lock(owner->mutex);
      const nycdesk::session::UnlockServiceClient::Snapshot snapshot =
          owner->unlock_service != nullptr ? owner->unlock_service->snapshot()
                                           : nycdesk::session::UnlockServiceClient::Snapshot{};
      owner->unlock_have_state = snapshot.have_state ? 1 : 0;
      owner->unlock_running = snapshot.running ? 1 : 0;
      owner->unlock_available = snapshot.available ? 1 : 0;
      owner->unlock_error_code = FfiUnlockServiceError(snapshot.error_code);
      owner->unlock_seq = snapshot.seq;
      owner->unlock_pending = snapshot.pending ? 1 : 0;
      owner->unlock_message = snapshot.message;
      running = owner->unlock_running;
      available = owner->unlock_available;
      seq = owner->unlock_seq;
      std::memcpy(owner->unlock_state_payload.data(), &running, sizeof(running));
      std::memcpy(owner->unlock_state_payload.data() + sizeof(running), &available,
                  sizeof(available));
      std::memcpy(owner->unlock_state_payload.data() + sizeof(running) + sizeof(available), &seq,
                  sizeof(seq));
    }
    EmitEvent(owner, NYCDESK_EVENT_UNLOCK_SERVICE_STATE, owner->unlock_state_payload.data(),
              static_cast<std::uint32_t>(owner->unlock_state_payload.size()));
  };

  // 远程解锁（v1.36）：以 UnlockClient 的快照为唯一真相。事件只是唤醒信号，Dart 一律
  // 读 nycdesk_unlock_status 快照；口令绝不进快照、事件或 message。
  config.on_unlock_ack = [weak_state](const nycdesk::protocol::UnlockAck&) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    int32_t ok = 0;
    int32_t error_code = NYCDESK_UNLOCK_ERR_NONE;
    std::uint32_t seq = 0;
    {
      std::lock_guard<std::mutex> lock(owner->mutex);
      const nycdesk::session::UnlockClient::Snapshot snapshot =
          owner->unlock != nullptr ? owner->unlock->snapshot()
                                   : nycdesk::session::UnlockClient::Snapshot{};
      owner->unlock_ack_have_state = snapshot.have_state ? 1 : 0;
      owner->unlock_ack_ok = snapshot.ok ? 1 : 0;
      owner->unlock_ack_error = static_cast<int32_t>(snapshot.error_code);
      owner->unlock_ack_seq = snapshot.seq;
      owner->unlock_ack_pending = snapshot.pending ? 1 : 0;
      owner->unlock_ack_message = snapshot.message;
      ok = owner->unlock_ack_ok;
      error_code = owner->unlock_ack_error;
      seq = owner->unlock_ack_seq;
      std::memcpy(owner->unlock_ack_payload.data(), &ok, sizeof(ok));
      std::memcpy(owner->unlock_ack_payload.data() + sizeof(ok), &error_code, sizeof(error_code));
      std::memcpy(owner->unlock_ack_payload.data() + sizeof(ok) + sizeof(error_code), &seq,
                  sizeof(seq));
    }
    EmitEvent(owner, NYCDESK_EVENT_UNLOCK_STATE, owner->unlock_ack_payload.data(),
              static_cast<std::uint32_t>(owner->unlock_ack_payload.size()));
  };

  // 摄像头帧：走**摄像头那块**纹理。没有纹理（界面还没建）就只计数 —— 这与桌面帧
  // 「没有纹理就静默跳过」同一条纪律，区别是这里要留下计数，否则界面无法区分
  // 「对端没推流」和「推了但没上屏」。
  config.on_camera_frame = [weak_state](const nycdesk::media::DecodedFrame& decoded) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner || decoded.data == nullptr || decoded.width == 0 || decoded.height == 0) {
      return;
    }
    RendererHandle renderer;
    {
      std::lock_guard<std::mutex> lock(owner->mutex);
      renderer = owner->camera_renderer;
    }
    if (!renderer) {
      return;
    }
    nycdesk::media::FrameBuffer frame{};
    frame.data = const_cast<std::uint8_t*>(decoded.data);  // PresentNv12 只读
    frame.size = decoded.size;
    frame.width = decoded.width;
    frame.height = decoded.height;
    frame.stride = decoded.stride;
    frame.format = decoded.format;
    frame.timestamp_us = decoded.pts_us;
    // 与桌面帧一样不在锁内 Present：相机落帧回调会再锁同一把 mutex。
    if (IsOk(renderer->Present(frame))) {
      std::lock_guard<std::mutex> lock(owner->mutex);
      ++owner->camera_frames;
    }
  };

  config.on_input_stats = [weak_state](const nycdesk::protocol::InputStats& stats) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    // 快照整体覆盖：这些字段都是累计值，被控端每次推的就是完整一份。
    std::lock_guard<std::mutex> lock(owner->mutex);
    owner->input_stats = stats;
  };

  config.on_input_rtt_ms = [weak_state](std::uint32_t rtt_ms) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    std::lock_guard<std::mutex> lock(owner->mutex);
    owner->input_rtt_ms = rtt_ms;
  };

  config.on_session_ready = [weak_state]() {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    owner->session_established.store(true);
  };

  // v1.19：对端指纹（成功与失败都报）。失败时它是「对面实际是谁」——错 pin 的用户唯一
  // 能做的是把配置改成它，所以这条比任何日志都重要。
  config.on_peer_pin = [weak_state](std::string_view pin) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    std::lock_guard<std::mutex> lock(owner->mutex);
    owner->peer_pin.assign(pin);
  };

  // 光标通道（schema_rev 26）：接收侧状态机由 State 持有，RunClient 只往里写。
  // 常驻会话与一次性会话都挂 —— 一次性会话里它只是"没人读"，不会发多余字节
  // （协商声明只在 Active 且 cursor_client 非空时发一次）。
  config.cursor_client = &state->cursor_client;

  config.on_session_start = [weak_state](const nycdesk::protocol::Start& start) {
    const std::shared_ptr<State> owner = weak_state.lock();
    if (!owner) {
      return;
    }
    std::lock_guard<std::mutex> lock(owner->mutex);
    owner->remote_cursor_baked = start.cursor_baked ? 1 : 0;
    // schema_rev 10：被控端在 START 里回报它自己枚举到的屏表。
    owner->remote_displays = start.displays;
  };

  // v1.16 文件互传：只有常驻会话才挂（一次性会话的语义是"发完就走"）。
  // 事件出口把快照写进 state，再用既有的事件回调送到 Dart —— 与帧回调同一条路，
  // 原生线程绝不碰 platform channel。
  if (persistent) {
    auto bridge = std::make_shared<nycdesk::session::FileTransferBridge>(
        std::string(host) + ":" + std::to_string(static_cast<unsigned>(port)));
    bridge->set_event_sink([weak_state](const nycdesk::session::FileTransferBridge::Event& event) {
      const std::shared_ptr<State> owner = weak_state.lock();
      if (!owner) {
        return;
      }
      int32_t kind = NYCDESK_EVENT_FILE_PROGRESS;
      int32_t outcome = NYCDESK_TRANSFER_NONE;
      switch (event.outcome) {
        case nycdesk::session::FileTransferBridge::Outcome::kSent:
          outcome = NYCDESK_TRANSFER_SENT;
          break;
        case nycdesk::session::FileTransferBridge::Outcome::kReceived:
          outcome = NYCDESK_TRANSFER_RECEIVED;
          break;
        case nycdesk::session::FileTransferBridge::Outcome::kFailed:
          outcome = NYCDESK_TRANSFER_FAILED;
          break;
        case nycdesk::session::FileTransferBridge::Outcome::kDeclined:
          outcome = NYCDESK_TRANSFER_DECLINED;
          break;
        case nycdesk::session::FileTransferBridge::Outcome::kCancelled:
          outcome = NYCDESK_TRANSFER_CANCELLED;
          break;
        case nycdesk::session::FileTransferBridge::Outcome::kNone:
          outcome = NYCDESK_TRANSFER_NONE;
          break;
      }
      switch (event.kind) {
        case nycdesk::session::FileTransferBridge::EventKind::kIncoming:
          kind = NYCDESK_EVENT_FILE_INCOMING;
          break;
        case nycdesk::session::FileTransferBridge::EventKind::kProgress:
          kind = NYCDESK_EVENT_FILE_PROGRESS;
          break;
        case nycdesk::session::FileTransferBridge::EventKind::kResult:
          kind = NYCDESK_EVENT_FILE_RESULT;
          break;
      }
      {
        std::lock_guard<std::mutex> lock(owner->mutex);
        owner->transfer_snapshot.struct_size = sizeof(NycdeskTransferInfo);
        owner->transfer_snapshot.id = event.id;
        owner->transfer_snapshot.event = kind;
        owner->transfer_snapshot.outcome = outcome;
        owner->transfer_snapshot.outgoing = event.outgoing ? 1 : 0;
        owner->transfer_snapshot.total = event.total;
        owner->transfer_snapshot.transferred = event.transferred;
        owner->transfer_snapshot.rate_bps = event.rate_bps;
        owner->transfer_snapshot.paused = event.paused ? 1 : 0;
        owner->transfer_name = event.name;
        owner->transfer_peer = event.peer;
        owner->transfer_path = event.path;
        owner->transfer_detail = event.detail;
      }
      std::uint8_t payload[4] = {static_cast<std::uint8_t>(event.id & 0xFFu),
                                 static_cast<std::uint8_t>((event.id >> 8) & 0xFFu),
                                 static_cast<std::uint8_t>((event.id >> 16) & 0xFFu),
                                 static_cast<std::uint8_t>((event.id >> 24) & 0xFFu)};
      EmitEvent(owner, kind, payload, sizeof(payload));
    });
    config.file_transfer = bridge;
    std::lock_guard<std::mutex> lock(state->mutex);
    state->file_transfer = bridge;
    state->transfer_snapshot = NycdeskTransferInfo{};
  }

  // 剪贴板（v1.27，schema_rev 34）：与文件互传同一个常驻会话，但**独立开关** ——
  // 剪贴板里可能有密码，而"能传文件"不等于"同意同步剪贴板"。
  if (persistent) {
    auto clipboard = std::make_shared<nycdesk::session::ClipboardBridge>(
        std::string(host) + ":" + std::to_string(static_cast<unsigned>(port)));
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (state->clipboard_backend == nullptr) {
        nycdesk::session::ClipboardBackend* raw_backend = nullptr;
        const nycdesk::Status created = nycdesk::session::CreateClipboardBackend(&raw_backend);
        if (!nycdesk::IsOk(created) || raw_backend == nullptr) {
          // Linux 桌面壳走这条路：界面显示"本端不支持剪贴板"，而不是按下去毫无反应。
          std::printf("clipboard backend ok=0 reason=%s\n", nycdesk::StatusName(created));
          std::fflush(stdout);
        } else {
          state->clipboard_backend.reset(raw_backend);
        }
      }
      clipboard->set_backend(state->clipboard_backend.get());
      // **不**设 path_mapper：主控端没有"浏览根"这个概念（它是浏览别人的那一侧）。
      // 于是"主控端复制了文件、被控端要粘贴"这一支会如实回 CLIPBOARD_UNAVAILABLE
      // （files are outside the browse root），而不是把本机路径原样发给对端 ——
      // 后者等于把主控端的目录结构泄漏出去，而且对端根本读不到那些路径。
      // 反向（被控端复制文件、主控端粘贴）走的是被控端的 FileBrowser，那条路是通的。
      state->clipboard = clipboard;
      state->clipboard_hint.clear();
      state->clipboard_detail.clear();
    }
    // 状态变化 → 一条 CLIPBOARD_STATE 事件（payload = 4 字节小端 remote_seq）。
    // 桥只在快照真的变了时才调它，所以这里不必再节流。
    clipboard->set_state_sink([weak_state](const nycdesk::session::ClipboardBridge::Snapshot& s) {
      const std::shared_ptr<State> owner = weak_state.lock();
      if (!owner) {
        return;
      }
      {
        std::lock_guard<std::mutex> lock(owner->mutex);
        owner->clipboard_hint = s.remote_hint;
        owner->clipboard_detail = s.detail;
        owner->clipboard_state_payload[0] = static_cast<std::uint8_t>(s.remote_seq & 0xFFu);
        owner->clipboard_state_payload[1] = static_cast<std::uint8_t>((s.remote_seq >> 8) & 0xFFu);
        owner->clipboard_state_payload[2] = static_cast<std::uint8_t>((s.remote_seq >> 16) & 0xFFu);
        owner->clipboard_state_payload[3] = static_cast<std::uint8_t>((s.remote_seq >> 24) & 0xFFu);
      }
      EmitEvent(owner, NYCDESK_EVENT_CLIPBOARD_STATE, owner->clipboard_state_payload.data(),
                static_cast<std::uint32_t>(owner->clipboard_state_payload.size()));
    });
    config.clipboard = clipboard;
  }

  // 文件管理的写操作挂在同一个常驻会话上（与浏览/传输共用通道）。一次性会话不挂：
  // 那时没有 UI 在等应答，而排队会一直堆到进程退出。
  if (persistent) {
    auto manager = std::make_shared<nycdesk::session::FileManagerBridge>(
        std::string(host) + ":" + std::to_string(static_cast<unsigned>(port)));
    manager->set_event_sink([weak_state](const nycdesk::session::FileManagerBridge::Event& event) {
      const std::shared_ptr<State> owner = weak_state.lock();
      if (!owner) {
        return;
      }
      {
        std::lock_guard<std::mutex> lock(owner->mutex);
        owner->file_op_json = event.json;
        owner->file_op_kind = static_cast<int32_t>(event.kind);
      }
      const int32_t kind = static_cast<int32_t>(event.kind);
      const std::uint8_t payload[4] = {static_cast<std::uint8_t>(kind & 0xFF),
                                       static_cast<std::uint8_t>((kind >> 8) & 0xFF),
                                       static_cast<std::uint8_t>((kind >> 16) & 0xFF),
                                       static_cast<std::uint8_t>((kind >> 24) & 0xFF)};
      EmitEvent(owner, NYCDESK_EVENT_FILE_OP, payload, sizeof(payload));
    });
    config.file_manager = manager;
    std::lock_guard<std::mutex> lock(state->mutex);
    state->file_manager = manager;
    state->file_op_kind = -1;
  }

  const std::shared_ptr<State> shared = state;
  try {
    std::thread worker([shared, config, persistent, prepare]() mutable {
      EmitEvent(shared, NYCDESK_EVENT_CONNECTING, nullptr, 0);
      if (prepare) {
        const Status prepared = prepare(&config);
        if (!IsOk(prepared)) {
          // prepare 已经把原因写进 last_error 并发过 FAILED：这里只收尾。
          EmitEvent(shared, NYCDESK_EVENT_DISCONNECTED, nullptr, 0);
          FinishSession(shared);
          return;
        }
      }
      bool connected_once = false;
      for (;;) {
        if (shared->cancel_requested.load()) {
          break;
        }
        const Status status = nycdesk::session::RunClient(config);
        if (nycdesk::IsOk(status)) {
          if (!connected_once) {
            connected_once = true;
            EmitEvent(shared, NYCDESK_EVENT_CONNECTED, nullptr, 0);
          }
          if (!persistent || shared->cancel_requested.load()) {
            break;
          }
          // 两轮之间给取消一个检查点，避免忙等。
          std::this_thread::sleep_for(std::chrono::milliseconds(50));
          continue;
        }
        int32_t code_value = ToFfi(status);
        if (code_value == NYCDESK_ERR_INTERNAL && !config.srp_code.empty()) {
          code_value = NYCDESK_ERR_AUTH;
        }
        std::string pin_message;
        const char* message = "会话失败";
        if (code_value == NYCDESK_ERR_AUTH) {
          message = "配对认证失败";
        } else if (code_value == NYCDESK_ERR_TIMEOUT && !config.srp_code.empty()) {
          // 带码却等到超时 = 对端没有应答配对（码错/旧宿主/端口不对）。说「会话超时」
          // 会把人指向网络，而真正要找的是对面那份配对码。
          message = "配对超时（对端没有应答配对请求）";
        } else if (code_value == NYCDESK_ERR_TLS_PIN_MISMATCH) {
          // 用户看到的是"证书不匹配"，而不是"连接失败"：前者指向配置，后者指向网络。
          // 而且必须同时给出「对面是谁 / 你配置的是谁」：只说"不匹配"，用户唯一的动作
          // 是去别处把指纹找出来（NYCD-118）。
          std::string observed;
          std::string configured;
          {
            std::lock_guard<std::mutex> lock(shared->mutex);
            observed = shared->peer_pin;
            configured = shared->configured_pin;
          }
          pin_message = "服务器证书与配置的 pin 不匹配（TLS_PIN_MISMATCH）：对方是 " +
                        (observed.empty() ? std::string("（未取得）") : observed) + "，你配置的是 " +
                        (configured.empty() ? std::string("（未配置）") : configured);
          message = pin_message.c_str();
        }
        SetError(shared, code_value, message);
        EmitEvent(shared, NYCDESK_EVENT_FAILED, reinterpret_cast<const uint8_t*>(message),
                  static_cast<uint32_t>(std::strlen(message)));
        break;
      }
      EmitEvent(shared, NYCDESK_EVENT_DISCONNECTED, nullptr, 0);
      FinishSession(shared);
    });
    std::lock_guard<std::mutex> lock(state->mutex);
    state->session = std::move(worker);
  } catch (...) {
    FinishSession(state);
    return Fail(state, NYCDESK_ERR_INTERNAL, "无法创建会话线程");
  }
  return NYCDESK_OK;
}

// identity_options 为空 = 明文监听；非空 = 会话通道 TLS，并把本端 SPKI pin 拷到 out_pin
// （调用方拿它下发给主控端）。
//
// require_code / allow_unauthenticated 是 v1.17 的认证表态：前者非空就强制 SRP-6a，
// 后者非 0 就是"我明确不要认证"。两者都没有时这里直接拒 —— 不建线程、不监听。
// 这一层必须自己判，不能只靠 RunHost：RunHost 会拒，但那时线程已经起来了，调用方拿到的
// 是一条异步失败（要轮询 last_error），而"参数就没表态"是同步就能回答的事。
int32_t StartHostSession(const std::shared_ptr<State>& state, const char* bind_addr, uint16_t port,
                         int32_t allow_control,
                         const nycdesk::transport::TlsServerIdentityOptions* identity_options,
                         char* out_pin, std::size_t out_pin_capacity, const char* require_code,
                         int32_t allow_unauthenticated) {
  if (!ValidHost(bind_addr)) {
    return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的监听地址");
  }
  if (allow_control != 0) {
    return Fail(state, NYCDESK_ERR_UNSUPPORTED, "v1 未接线被控端输入注入");
  }
  const bool has_code = require_code != nullptr && require_code[0] != '\0';
  if (!has_code && allow_unauthenticated == 0) {
    return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT,
                "被控端监听必须表态认证方式：require_code 给配对码，或 allow_unauthenticated=1");
  }
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->session.joinable() && !state->session_finished) {
      // 持锁路径：必须用 SetErrorLocked，SetError 会在这把非递归锁上重入（见其注释）。
      SetErrorLocked(state, NYCDESK_ERR_ALREADY_RUNNING, "会话线程已在运行");
      return NYCDESK_ERR_ALREADY_RUNNING;
    }
  }
  {
    std::unique_lock<std::mutex> lock(state->mutex);
    if (state->session.joinable()) {
      lock.unlock();
      state->session.join();
      lock.lock();
    }
    state->session_finished = false;
    state->session_running.store(true);
    state->stop_requested.store(false);
    state->session_tls = false;
    // 新会话必须清掉上一次的失败码，否则“失败后重试成功”会被旧错误码判成失败。
    state->last_error_code = NYCDESK_OK;
    state->last_error.clear();
    state->frame_failure_reason = NYCDESK_FRAME_REASON_NONE;
  }

  nycdesk::session::HostConfig config;
  nycdesk::CopyTextTruncated(config.bind_addr, sizeof(config.bind_addr), bind_addr);
  config.port = port;
  config.echo = true;
  config.echo_only = true;  // 自动化/桌面壳路径绝不注入本机键鼠
  config.max_messages = 0;
  config.print_port = false;
#if defined(_WIN32)
  // 与 host/main.cpp 同一注入点（NYCD-511 L2）：FFI listen 若将来打开视频，
  // 活跃采集需要精确睡眠；当前 video=false 时 HostVideoPipeline 不会调用它。
  config.sleep_ms = &nycdesk::media::win::PreciseSleepMs;
#endif
  // 停止信号必须接到 HostConfig：RunHost 的 accept 循环只认它（NYCD-351 N-02）。
  config.stop_requested = &state->stop_requested;
  // 认证方式完全由调用方给（v1.17）：这里只做搬运，不替它选默认值。
  if (has_code) {
    config.require_code = require_code;
  }
  config.allow_unauthenticated = allow_unauthenticated != 0;

  // 身份必须活到会话线程结束：放进 shared_ptr 让 worker 捕获，避免 dangling。
  std::shared_ptr<nycdesk::transport::TlsServerIdentity> identity;
  if (identity_options != nullptr) {
    nycdesk::transport::TlsServerIdentity* raw_identity = nullptr;
    const Status made = nycdesk::transport::CreateTlsServerIdentity(*identity_options, &raw_identity);
    if (!nycdesk::IsOk(made) || raw_identity == nullptr) {
      return Fail(state, ToFfi(made), "会话 TLS 身份创建失败（检查证书 PFX 路径/口令）");
    }
    identity.reset(raw_identity);
    config.tls_identity = identity.get();
    if (out_pin != nullptr && out_pin_capacity > 0) {
      const std::string_view pin = identity->SpkiPin();
      nycdesk::CopyTextTruncated(out_pin, out_pin_capacity, std::string(pin).c_str());
    }
  }

  const std::shared_ptr<State> shared = state;
  try {
    std::thread worker([shared, config, identity]() {
      EmitEvent(shared, NYCDESK_EVENT_CONNECTING, nullptr, 0);
      const Status status = nycdesk::session::RunHost(config);
      if (nycdesk::IsOk(status)) {
        EmitEvent(shared, NYCDESK_EVENT_CONNECTED, nullptr, 0);
        EmitEvent(shared, NYCDESK_EVENT_DISCONNECTED, nullptr, 0);
      } else {
        const int32_t code_value = ToFfi(status);
        const char* message = "监听失败";
        SetError(shared, code_value, message);
        EmitEvent(shared, NYCDESK_EVENT_FAILED, reinterpret_cast<const uint8_t*>(message),
                  static_cast<uint32_t>(std::strlen(message)));
      }
      FinishSession(shared);
    });
    std::lock_guard<std::mutex> lock(state->mutex);
    state->session = std::move(worker);
  } catch (...) {
    FinishSession(state);
    return Fail(state, NYCDESK_ERR_INTERNAL, "无法创建监听线程");
  }
  return NYCDESK_OK;
}

// endpoint = "host:port" 或 "host:port:配对码"。
bool ParseEndpoint(const char* endpoint, std::string* host, uint16_t* port, std::string* code) {
  if (endpoint == nullptr) {
    return false;
  }
  const std::string text(endpoint);
  const std::size_t first = text.find(':');
  if (first == std::string::npos || first == 0 || first + 1 >= text.size()) {
    return false;
  }
  const std::size_t second = text.find(':', first + 1);
  const std::string host_part = text.substr(0, first);
  const std::string port_part = text.substr(first + 1, (second == std::string::npos)
                                                          ? std::string::npos
                                                          : second - first - 1);
  if (port_part.empty() || port_part.size() > 5) {
    return false;
  }
  int value = 0;
  for (const char ch : port_part) {
    if (ch < '0' || ch > '9') {
      return false;
    }
    value = value * 10 + (ch - '0');
  }
  if (value <= 0 || value > 65535) {
    return false;
  }
  *host = host_part;
  *port = static_cast<uint16_t>(value);
  *code = (second == std::string::npos) ? std::string() : text.substr(second + 1);
  return true;
}

}  // namespace

struct NycdeskInstance {
  std::shared_ptr<State> state;
};

namespace {

// win_media 的落帧回调：复用 State 里既有的 event callback 槽，避免新建线程。
// payload 是两个小端 uint32（宽、高）。它指向 State 里的固定缓冲，不是栈上临时数组：
// 回调是 NativeCallable.listener，在 Dart isolate 上异步执行，指向栈的 payload 必然是悬垂；
// 缓冲地址在 State 生命周期内不变，内容只在下一帧落帧时被同一个线程改写。
void OnRendererFrameReady(void* ctx, std::int64_t /*texture_id*/, std::uint16_t width,
                          std::uint16_t height) noexcept {
  auto* frame_ctx = static_cast<FrameEventCtx*>(ctx);
  if (frame_ctx == nullptr) {
    return;
  }
  const std::shared_ptr<State> state = frame_ctx->state.lock();
  if (!state) {
    return;  // 实例已销毁：这一帧没人接收，安静丢弃
  }
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->frame_width = width;
    state->frame_height = height;
    // 成功落帧即清失败原因：下一次失败要重新上报，而不是被「已经报过」吞掉。
    state->frame_failure_reason = NYCDESK_FRAME_REASON_NONE;
    std::memcpy(state->frame_ready_payload.data(), &state->frame_width, sizeof(state->frame_width));
    std::memcpy(state->frame_ready_payload.data() + 4, &state->frame_height,
                sizeof(state->frame_height));
  }
  EmitEvent(state, NYCDESK_EVENT_FRAME_READY, state->frame_ready_payload.data(),
            static_cast<std::uint32_t>(state->frame_ready_payload.size()));
}

// 摄像头纹理落帧的回调。与 OnRendererFrameReady 分开而不是带一个 stream 参数：
// 两条帧流的消费者不同（桌面画面 vs 会话里的小窗），共用一个事件会让 Dart 侧
// 必须先去查「这一帧到底是哪一路」再决定 markFrame 哪个纹理 —— 那就是一次竞态。
void OnCameraFrameReady(void* ctx, std::int64_t /*texture_id*/, std::uint16_t width,
                        std::uint16_t height) noexcept {
  auto* frame_ctx = static_cast<FrameEventCtx*>(ctx);
  if (frame_ctx == nullptr) {
    return;
  }
  const std::shared_ptr<State> state = frame_ctx->state.lock();
  if (!state) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->camera_frame_width = width;
    state->camera_frame_height = height;
    std::memcpy(state->camera_frame_payload.data(), &state->camera_frame_width,
                sizeof(state->camera_frame_width));
    std::memcpy(state->camera_frame_payload.data() + 4, &state->camera_frame_height,
                sizeof(state->camera_frame_height));
  }
  EmitEvent(state, NYCDESK_EVENT_CAMERA_FRAME_READY, state->camera_frame_payload.data(),
            static_cast<std::uint32_t>(state->camera_frame_payload.size()));
}

}  // namespace

extern "C" {

int32_t nycdesk_abi_version(void) { return NYCDESK_FFI_ABI; }

const char* nycdesk_version(void) { return kVersionString; }

int32_t nycdesk_verify_ecdsa_p256(const uint8_t* der_signature, size_t der_signature_len,
                                  const uint8_t* digest32, const uint8_t* public_key_spki,
                                  size_t public_key_spki_len) {
  try {
    // 三态映射与 docs/desktop-ffi-v1.md §4 一致：签名不对是 AUTH（安全拒绝），
    // 参数/公钥不可用是 INVALID_ARGUMENT（调用方的错，处置方向完全不同）。
    // 平台没有实现（Linux v1）时如实返回 UNSUPPORTED，不返回 AUTH —— 那会让 UI 把
    // 「这个平台不会验签」显示成「清单被篡改」。
    const Status verdict = nycdesk::ffi_platform::VerifyEcdsaP256Signature(
        der_signature, der_signature_len, digest32, public_key_spki, public_key_spki_len);
    if (IsOk(verdict)) {
      return NYCDESK_OK;
    }
    if (verdict == Status::PinMismatch) {
      return NYCDESK_ERR_AUTH;
    }
    if (verdict == Status::NotSupported) {
      return NYCDESK_ERR_UNSUPPORTED;
    }
    return NYCDESK_ERR_INVALID_ARGUMENT;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

NycdeskInstance* nycdesk_create(void) {
  try {
    auto* instance = new (std::nothrow) NycdeskInstance();
    if (instance == nullptr) {
      return nullptr;
    }
    instance->state = std::make_shared<State>();
    return instance;
  } catch (...) {
    return nullptr;
  }
}

void nycdesk_destroy(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    // 先置停止信号：listen 线程阻塞在 accept 上时靠 stop_requested 在 200ms 内收工，
    // 不必等满 16s 再 detach（detach 的线程会继续持有 State 直到进程退出）。
    state->stop_requested.store(true);
    state->cancel_requested.store(true);
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->accepting_callbacks = false;
      state->event_callback = nullptr;
      state->input_callback = nullptr;
    }
    ReleaseInput(state.get());
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      ReleaseTexture(state.get());
    }
    std::thread worker;
    {
      std::unique_lock<std::mutex> lock(state->mutex);
      worker = std::move(state->session);
    }
    if (worker.joinable()) {
      bool finished = false;
      {
        std::unique_lock<std::mutex> lock(state->mutex);
        // 正常会话（含 SRP 超时）应在 16s 内收敛；listen 无客户端时不会，超时后分离，
        // 状态由 shared_ptr 续命，避免 destroy 永久卡住 Flutter UI。
        finished = state->session_done.wait_for(lock, std::chrono::seconds(16),
                                                [&state]() { return state->session_finished; });
      }
      if (finished) {
        worker.join();
      } else {
        worker.detach();
      }
    }
    delete instance;
  } catch (...) {
    // destroy 是最后一道边界：绝不把 C++ 异常抛回 Dart。
  }
}

int32_t nycdesk_set_event_callback(NycdeskInstance* instance, NycdeskEventCallback callback,
                                   void* ctx) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  std::lock_guard<std::mutex> lock(instance->state->mutex);
  instance->state->event_callback = callback;
  instance->state->event_ctx = ctx;
  return NYCDESK_OK;
}

int32_t nycdesk_set_input_callback(NycdeskInstance* instance, NycdeskInputCallback callback,
                                   void* ctx) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  std::lock_guard<std::mutex> lock(instance->state->mutex);
  instance->state->input_callback = callback;
  instance->state->input_ctx = ctx;
  return NYCDESK_OK;
}

const char* nycdesk_last_error(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  // 拷贝到线程私有缓冲再返回。
  // 为什么不能直接返回 state->last_error.c_str()：拿到指针后锁就放掉了，会话线程随时
  // SetError() 触发 std::string 重新分配，调用方读到的是已释放内存。thread_local 让
  // 每个调用者线程各有一份，返回后只在「本线程下一次调用」时失效（与头文件契约一致）。
  thread_local std::string buffer;
  std::lock_guard<std::mutex> lock(instance->state->mutex);
  buffer = instance->state->last_error;
  return buffer.c_str();
}

int32_t nycdesk_frame_status(NycdeskInstance* instance, NycdeskFrameStatus* out) {
  if (instance == nullptr || out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  // 结构体只在末尾追加字段（docs §1 规则 4）：调用方报自己的 size，旧调用方拿不到
  // 新增字段，但**不会**因为 DLL 变新而直接失败。
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kBaseSize =
      offsetof(NycdeskFrameStatus, texture_height) + sizeof(std::uint32_t);
  constexpr std::size_t kCursorBakedEnd =
      offsetof(NycdeskFrameStatus, cursor_baked) + sizeof(std::int32_t);
  if (reported < kBaseSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  std::lock_guard<std::mutex> lock(instance->state->mutex);
  out->failure_reason = instance->state->frame_failure_reason;
  out->frame_width = instance->state->frame_width;
  out->frame_height = instance->state->frame_height;
  out->texture_width = instance->state->texture_width;
  out->texture_height = instance->state->texture_height;
  if (reported >= kCursorBakedEnd) {
    out->cursor_baked = instance->state->remote_cursor_baked;
  }
  return NYCDESK_OK;
}

int32_t nycdesk_cursor_state(NycdeskInstance* instance, NycdeskCursorState* out) {
  if (instance == nullptr || out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  // 与帧状态同一条纪律：结构体只在末尾追加字段，调用方报自己的 size。
  constexpr std::size_t kBaseSize = offsetof(NycdeskCursorState, pixels_len) + sizeof(std::uint32_t);
  if (out->struct_size < kBaseSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  nycdesk::session::CursorClient::View view;
  const bool drawable = instance->state->cursor_client.Snapshot(&view, nullptr);
  out->enabled = view.enabled ? 1 : 0;
  // 没有位图时 pixels_len 也要如实给（调用方据此知道"形状还没到，先别画"）。
  out->visible = drawable && view.visible ? 1 : 0;
  out->x_norm = view.x_norm;
  out->y_norm = view.y_norm;
  out->shape_id = view.shape_id;
  out->transform_version = view.transform_version;
  out->display_id = view.display_id;
  out->width = view.width;
  out->height = view.height;
  out->hotspot_x = view.hotspot_x;
  out->hotspot_y = view.hotspot_y;
  out->pixels_len = static_cast<std::uint32_t>(
      static_cast<std::size_t>(view.width) * static_cast<std::size_t>(view.height) * 4u);
  if (offsetof(NycdeskCursorState, revision) + sizeof(std::uint64_t) <= out->struct_size) {
    out->revision = view.revision;
  }
  return NYCDESK_OK;
}

int32_t nycdesk_cursor_pixels(NycdeskInstance* instance, uint8_t* out, uint32_t capacity,
                              uint32_t* out_len) {
  if (instance == nullptr || out_len == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  *out_len = 0;
  nycdesk::session::CursorClient::View view;
  std::vector<std::uint8_t> pixels;
  if (!instance->state->cursor_client.Snapshot(&view, &pixels)) {
    return NYCDESK_OK;  // 没有可画的形状：0 字节，不是错误
  }
  *out_len = static_cast<std::uint32_t>(pixels.size());
  if (out == nullptr || capacity < pixels.size()) {
    // 缓冲不够：如实返回需要多少（调用方按 pixels_len 重试），不写半张位图。
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  std::memcpy(out, pixels.data(), pixels.size());
  return NYCDESK_OK;
}

int32_t nycdesk_frame_copy(NycdeskInstance* instance, uint8_t* out, uint32_t capacity,
                           NycdeskFrameView* view) {
  if (instance == nullptr || view == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  // 结构体只在末尾追加字段：调用方报自己的 size，太旧的布局直接拒（读越界比报错糟）。
  constexpr std::size_t kMinimumSize = offsetof(NycdeskFrameView, stride) + sizeof(std::uint32_t);
  if (view->struct_size < kMinimumSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    // 先取一份 renderer 的引用再放锁：Present 在会话线程上跑，长时间持锁会让落帧变慢。
    RendererHandle renderer;
    {
      std::lock_guard<std::mutex> lock(instance->state->mutex);
      renderer = instance->state->renderer;
    }
    if (renderer == nullptr) {
      return NYCDESK_ERR_NOT_FOUND;  // 还没建纹理/渲染器
    }
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride = 0;
    std::uint64_t sequence = 0;
    std::uint64_t timestamp_us = 0;
    const Status status = nycdesk::ffi_platform::CopyLatestFrame(
        renderer.get(), out, capacity, &width, &height, &stride, &sequence, &timestamp_us);
    view->width = width;
    view->height = height;
    view->stride = stride;
    view->sequence = sequence;
    view->timestamp_us = timestamp_us;
    if (IsOk(status)) {
      return NYCDESK_OK;
    }
    if (status == Status::NotFound) {
      return NYCDESK_ERR_NOT_FOUND;  // 还没有帧：调用方继续等，不是错误
    }
    if (status == Status::NotSupported) {
      return NYCDESK_ERR_UNSUPPORTED;  // Windows：走共享纹理
    }
    if (status == Status::InvalidArgument) {
      return NYCDESK_ERR_INVALID_ARGUMENT;  // 容量不够：按回填的尺寸扩容
    }
    return NYCDESK_ERR_INTERNAL;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_last_error_code(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  std::lock_guard<std::mutex> lock(instance->state->mutex);
  return instance->state->last_error_code;
}

int32_t nycdesk_connect(NycdeskInstance* instance, const char* endpoint) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    std::string host;
    std::string code;
    uint16_t port = 0;
    if (!ParseEndpoint(endpoint, &host, &port, &code)) {
      return Fail(instance->state, NYCDESK_ERR_INVALID_ARGUMENT, "连接地址格式应为 host:port[:配对码]");
    }
    return StartClientSession(instance->state, host.c_str(), port, code.c_str(), 1, 15000, false, nullptr,
                              false);
  } catch (...) {
    return Fail(instance->state, NYCDESK_ERR_INTERNAL, "连接参数处理异常");
  }
}

int32_t nycdesk_connect_ex(NycdeskInstance* instance, const char* host, uint16_t port,
                           const char* code, uint32_t messages, uint32_t timeout_ms) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    return StartClientSession(instance->state, host, port, code, messages, timeout_ms, false, nullptr, false);
  } catch (...) {
    return Fail(instance->state, NYCDESK_ERR_INTERNAL, "连接参数处理异常");
  }
}

int32_t nycdesk_connect_persistent(NycdeskInstance* instance, const char* host, uint16_t port,
                                   const char* code, uint32_t timeout_ms) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    // 每轮只发一条消息；worker 在轮次之间检查 cancel_requested。
    return StartClientSession(instance->state, host, port, code, 1, timeout_ms, true, nullptr, false);
  } catch (...) {
    return Fail(instance->state, NYCDESK_ERR_INTERNAL, "连接参数处理异常");
  }
}

// 信令失败分类 → ABI 错误码。判据在 signaling/bootstrap_outcome.hpp（MinGW 单测钉住），
// 这里只做"哪一种失败" → "哪个码"的翻译，不重新判定。
int32_t SignalingFailureToFfi(nycdesk::signaling::SignalingFailure failure) noexcept {
  using nycdesk::signaling::SignalingFailure;
  switch (failure) {
    case SignalingFailure::kNone:
      return NYCDESK_OK;
    case SignalingFailure::kInvalidArguments:
      return NYCDESK_ERR_INVALID_ARGUMENT;
    case SignalingFailure::kServerPinMismatch:
    case SignalingFailure::kServerChainIncomplete:
      // 两者都是"服务端身份无法成立"：重连不会变对，界面必须说证书/身份，不是"连不上"。
      return NYCDESK_ERR_TLS_PIN_MISMATCH;
    case SignalingFailure::kServerUnreachable:
    case SignalingFailure::kPeerUnreachable:
      return NYCDESK_ERR_IO;
    case SignalingFailure::kPairCodeRejected:
    case SignalingFailure::kIdentityRejected:
      return NYCDESK_ERR_AUTH;
    case SignalingFailure::kDeviceNotRegistered:
      return NYCDESK_ERR_NOT_FOUND;
    case SignalingFailure::kRateLimited:
      // 限流"稍后重试可能成功"（服务端给的语义就是这个），所以是 Busy 而不是 IoError。
      return NYCDESK_ERR_BUSY;
    case SignalingFailure::kTimeout:
      return NYCDESK_ERR_TIMEOUT;
    case SignalingFailure::kRelayUnavailable:
      return NYCDESK_ERR_NOT_FOUND;
    case SignalingFailure::kInternal:
      return NYCDESK_ERR_INTERNAL;
  }
  return NYCDESK_ERR_INTERNAL;
}

int32_t nycdesk_connect_via_signaling(NycdeskInstance* instance, const char* server_host,
                                      uint16_t server_port, const char* pair_code,
                                      const char* server_spki_pin_sha256_hex, uint32_t timeout_ms) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    const std::string host = server_host == nullptr ? std::string() : std::string(server_host);
    const std::string code = pair_code == nullptr ? std::string() : std::string(pair_code);
    const std::string pin =
        server_spki_pin_sha256_hex == nullptr ? std::string() : std::string(server_spki_pin_sha256_hex);
    // 形状判定在拨号之前：空 pin / 带端口的地址交到下层，用户看到的会是"证书不匹配"
    // 或"名字解析失败"，两者都指向错误的地方。
    nycdesk::signaling::SignalingFailure why = nycdesk::signaling::SignalingFailure::kNone;
    if (!nycdesk::signaling::ValidateSignalingArguments(host, server_port, code, pin, &why)) {
      return Fail(instance->state, NYCDESK_ERR_INVALID_ARGUMENT,
                  nycdesk::signaling::SignalingFailureText(why));
    }
    const std::uint32_t budget = timeout_ms == 0 ? 15000u : timeout_ms;
    nycdesk::signaling::BootstrapRequest request{};
    request.host = host;
    request.port = server_port;
    request.pair_code = code;
    request.spki_pin_sha256_hex = pin;
    request.dial_timeout_ms = 5000;
    // 中继票是推送语义，等它要比 lookup 长的预算（服务器要通知被控端并等它应答）。
    request.relay_wait_ms = budget;

    const std::weak_ptr<State> weak_state = instance->state;
    const SessionPrepare prepare = [weak_state, request](nycdesk::session::ClientConfig* config) -> Status {
      nycdesk::signaling::BootstrapResult resolved;
      const Status resolved_status = nycdesk::signaling::ResolveViaSignaling(request, &resolved);
      const std::shared_ptr<State> owner = weak_state.lock();
      if (!owner) {
        return Status::Internal;  // 实例已销毁：会话线程本该被取消
      }
      int32_t channel = NYCDESK_CHANNEL_UNKNOWN;
      if (resolved.transport_choice == "relay") {
        channel = NYCDESK_CHANNEL_RELAY;
      } else if (resolved.transport_choice == "direct") {
        channel = NYCDESK_CHANNEL_DIRECT;
      }
      {
        std::lock_guard<std::mutex> lock(owner->mutex);
        owner->signaling_info.struct_size = sizeof(NycdeskSignalingInfo);
        owner->signaling_info.used = 1;
        // dial 过了才算"服务端 pin 校验通过"：卡在 kDial 上时它没成立，不许写成 1。
        owner->signaling_info.server_pin_verified =
            resolved.stage == nycdesk::signaling::BootstrapStage::kDial ? 0 : 1;
        owner->signaling_info.lookup_ms = static_cast<uint32_t>(resolved.lookup_ms);
        owner->signaling_info.channel = channel;
        owner->signaling_info.candidates = static_cast<uint32_t>(resolved.candidates_total);
        owner->signaling_info.candidates_dialable = static_cast<uint32_t>(resolved.candidates_dialable);
        owner->signaling_info.session_pin_from_lookup = resolved.session_pin_from_lookup ? 1 : 0;
        owner->signaling_server =
            request.host + ":" + std::to_string(static_cast<unsigned>(request.port));
        owner->signaling_endpoint =
            resolved.endpoint_host.empty()
                ? std::string()
                : resolved.endpoint_host + ":" +
                      std::to_string(static_cast<unsigned>(resolved.endpoint_port));
      }
      if (!IsOk(resolved_status)) {
        std::string message = nycdesk::signaling::SignalingFailureText(resolved.failure);
        // 服务端码是排障的关键（PAIR_CODE_INVALID / RATE_LIMITED / RELAY_REQUIRED）：
        // 少了它，"码不对"与"被服务器限流"在界面上是同一句话。
        if (!resolved.server_error.code.empty()) {
          message += "（服务器：";
          message += resolved.server_error.code;
          if (!resolved.server_error.message.empty()) {
            message += " ";
            message += resolved.server_error.message;
          }
          message += "）";
        }
        Fail(owner, SignalingFailureToFfi(resolved.failure), message.c_str());
        return resolved_status;
      }
      // 成功：把解析结果变成会话配置。这是"信令 → 会话"的唯一转换点，漏一项的表现分别是：
      // 漏 endpoint = 拨回服务器；漏 session_pin = 没校验被控端身份；
      // 漏 relay = 明明申请了票却还在直连。
      nycdesk::CopyTextTruncated(config->endpoint.host, sizeof(config->endpoint.host),
                                 resolved.endpoint_host.c_str());
      config->endpoint.port = resolved.endpoint_port;
      config->session_id = resolved.session_id;
      if (!resolved.session_pin.empty()) {
        config->tls.peer_spki_pin_sha256_hex = resolved.session_pin;
      }
      if (resolved.relay) {
        config->relay = resolved.relay_endpoint;
      }
      {
        std::lock_guard<std::mutex> lock(owner->mutex);
        // 会话 pin 来自 lookup，所以"你配置的是谁"这条诊断必须换成它（NYCD-118 的文案用它）。
        owner->configured_pin = config->tls.peer_spki_pin_sha256_hex;
        owner->signaling_client = resolved.client;
      }
      // 打洞（NYCD-166）：端点交换与 punch_offer 转推都走这条已按 CA pin 校验的信令连接。
      // 时钟由 lambda 共同持有 —— 打洞成功后的可靠流会一直读它（局部时钟会让会话一建立就 AV）。
      if (resolved.client != nullptr && !config->session_id.empty()) {
        auto clock = std::make_shared<nycdesk::SteadyClock>();
        nycdesk::signaling::ClientPunchOptions punch_options{};
        punch_options.session_id = config->session_id;
        // 打洞窗口与会话里另外三个窗口同源（SessionBudget，NYCD-250）。
        punch_options.punch_timeout_ms = config->budget.punch_ms;
        // 每轮一条新票：服务端对重复提交是覆盖语义，换票才能把"这一轮"与上一轮分开。
        punch_options.ticket = static_cast<std::uint64_t>(
                                   std::chrono::steady_clock::now().time_since_epoch().count()) |
                               1ull;
        punch_options.stun_candidates = nycdesk::session::BuildStunCandidates(
            std::vector<nycdesk::transport::UdpAddress>{}, request.host);
        std::vector<nycdesk::transport::LocalIpv4> local;
        if (nycdesk::IsOk(nycdesk::transport::EnumerateLocalIpv4(&local)) && !local.empty()) {
          punch_options.self_local_host = local.front().addr;
        }
        const nycdesk::signaling::PunchCallback punch =
            nycdesk::signaling::MakeClientPunchSource(resolved.client.get(), punch_options, *clock);
        config->udp_punch = [clock, punch](const std::atomic<bool>* cancel,
                                           std::unique_ptr<nycdesk::transport::Socket>* out,
                                           std::string* reason,
                                           nycdesk::session::LinkFacts* facts) -> Status {
          return punch(cancel, out, reason, facts);
        };
      }
      // 通道结论以会话层为准：申请了中继但服务器没给票、回落直连这类情形只有它知道。
      config->on_link = [weak_state](nycdesk::session::LinkKind kind,
                                     const nycdesk::session::LinkFacts&) {
        const std::shared_ptr<State> link_owner = weak_state.lock();
        if (!link_owner) {
          return;
        }
        int32_t channel = NYCDESK_CHANNEL_UNKNOWN;
        switch (kind) {
          case nycdesk::session::LinkKind::kUdp:
            channel = NYCDESK_CHANNEL_PUNCH;
            break;
          case nycdesk::session::LinkKind::kRelay:
            channel = NYCDESK_CHANNEL_RELAY;
            break;
          case nycdesk::session::LinkKind::kDirect:
            channel = NYCDESK_CHANNEL_DIRECT;
            break;
        }
        std::lock_guard<std::mutex> lock(link_owner->mutex);
        link_owner->signaling_info.channel = channel;
      };
      return Status::Ok;
    };
    // host/port 传服务器地址只是为了让 StartClientSession 的入口校验与"在跑"判定成立；
    // prepare 会在会话线程里把它换成被控端地址。
    return StartClientSession(instance->state, host.c_str(), server_port, code.c_str(), 1, budget,
                              true, nullptr, true, prepare);
  } catch (...) {
    return Fail(instance->state, NYCDESK_ERR_INTERNAL, "信令连接参数处理异常");
  }
}

int32_t nycdesk_signaling_info(NycdeskInstance* instance, NycdeskSignalingInfo* out) {
  if (instance == nullptr || out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  // 只写调用方声明的那部分：老调用方传旧 size 不会因为 DLL 变新而失败。
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kBaseSize =
      offsetof(NycdeskSignalingInfo, server_pin_verified) + sizeof(std::int32_t);
  if (reported < kBaseSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  std::lock_guard<std::mutex> lock(instance->state->mutex);
  const NycdeskSignalingInfo& info = instance->state->signaling_info;
  out->used = info.used;
  out->server_pin_verified = info.server_pin_verified;
  constexpr std::size_t kLookupEnd = offsetof(NycdeskSignalingInfo, lookup_ms) + sizeof(std::uint32_t);
  if (reported >= kLookupEnd) {
    out->lookup_ms = info.lookup_ms;
  }
  constexpr std::size_t kChannelEnd = offsetof(NycdeskSignalingInfo, channel) + sizeof(std::int32_t);
  if (reported >= kChannelEnd) {
    out->channel = info.channel;
  }
  constexpr std::size_t kCandidatesEnd =
      offsetof(NycdeskSignalingInfo, candidates_dialable) + sizeof(std::uint32_t);
  if (reported >= kCandidatesEnd) {
    out->candidates = info.candidates;
    out->candidates_dialable = info.candidates_dialable;
  }
  constexpr std::size_t kSessionPinEnd =
      offsetof(NycdeskSignalingInfo, session_pin_from_lookup) + sizeof(std::int32_t);
  if (reported >= kSessionPinEnd) {
    out->session_pin_from_lookup = info.session_pin_from_lookup;
  }
  return NYCDESK_OK;
}

const char* nycdesk_signaling_server(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  thread_local std::string buffer;
  std::lock_guard<std::mutex> lock(instance->state->mutex);
  buffer = instance->state->signaling_server;
  return buffer.c_str();
}

const char* nycdesk_signaling_endpoint(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  thread_local std::string buffer;
  std::lock_guard<std::mutex> lock(instance->state->mutex);
  buffer = instance->state->signaling_endpoint;
  return buffer.c_str();
}

int32_t nycdesk_listen(NycdeskInstance* instance, const char*, uint16_t, int32_t) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  // v1.17 起这条老签名恒拒绝：它没有"用什么认证"的位置，而空码不再等于"跳过认证"。
  // 保留符号是为了让旧调用方拿到一条能照做的错误，而不是链接失败或悄悄开一个裸监听。
  // 其余参数**刻意不命名**：它们一个都不该被读到，命名只会给"顺手用一下 bind_addr"留门。
  return Fail(instance->state, NYCDESK_ERR_UNSUPPORTED,
              "nycdesk_listen 没有认证参数（v1.17 起停用），请改用 nycdesk_listen_auth");
}

int32_t nycdesk_listen_auth(NycdeskInstance* instance, const char* bind_addr, uint16_t port,
                            int32_t allow_control, const char* require_code,
                            int32_t allow_unauthenticated) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    return StartHostSession(instance->state, bind_addr, port, allow_control, nullptr, nullptr, 0,
                            require_code, allow_unauthenticated);
  } catch (...) {
    return Fail(instance->state, NYCDESK_ERR_INTERNAL, "监听参数处理异常");
  }
}

int32_t nycdesk_connect_tls(NycdeskInstance* instance, const char* host, uint16_t port, const char* code,
                            const char* peer_spki_pin_sha256_hex, uint32_t messages,
                            uint32_t timeout_ms) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  // v1.19（方案 §P1）：pin 可选。留空 = 身份交给配对码（SRP-6a）；但**认证不能两头都空**，
  // 既没 pin 又没码的会话是"加密但谁都能冒充"，比明文更危险（它看起来是安全的）。
  const bool has_pin = peer_spki_pin_sha256_hex != nullptr && peer_spki_pin_sha256_hex[0] != '\0';
  const bool has_code = code != nullptr && code[0] != '\0';
  if (!has_pin && !has_code) {
    return Fail(instance->state, NYCDESK_ERR_INVALID_ARGUMENT,
                "会话通道既没有 pin 也没有配对码：认证不能两头都空"
                "（给 spki_pin=<64 hex>，或给配对码走 SRP）");
  }
  try {
    return StartClientSession(instance->state, host, port, code, messages, timeout_ms, false,
                              peer_spki_pin_sha256_hex, true);
  } catch (...) {
    return Fail(instance->state, NYCDESK_ERR_INTERNAL, "连接参数处理异常");
  }
}

int32_t nycdesk_connect_persistent_tls(NycdeskInstance* instance, const char* host, uint16_t port,
                                       const char* code, const char* peer_spki_pin_sha256_hex,
                                       uint32_t timeout_ms) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  // 同 nycdesk_connect_tls：pin 可选，但「pin 与码都没有」仍然拒绝（v1.19）。
  const bool has_pin = peer_spki_pin_sha256_hex != nullptr && peer_spki_pin_sha256_hex[0] != '\0';
  const bool has_code = code != nullptr && code[0] != '\0';
  if (!has_pin && !has_code) {
    return Fail(instance->state, NYCDESK_ERR_INVALID_ARGUMENT,
                "会话通道既没有 pin 也没有配对码：认证不能两头都空"
                "（给 spki_pin=<64 hex>，或给配对码走 SRP）");
  }
  try {
    return StartClientSession(instance->state, host, port, code, 1, timeout_ms, true,
                              peer_spki_pin_sha256_hex, true);
  } catch (...) {
    return Fail(instance->state, NYCDESK_ERR_INTERNAL, "连接参数处理异常");
  }
}

int32_t nycdesk_listen_tls(NycdeskInstance* instance, const char*, uint16_t, int32_t, const char*,
                           const char*, const char*, char*, uint32_t) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  // 同 nycdesk_listen：没有认证位置就不许开监听（v1.17），参数同样刻意不命名。
  return Fail(instance->state, NYCDESK_ERR_UNSUPPORTED,
              "nycdesk_listen_tls 没有认证参数（v1.17 起停用），请改用 nycdesk_listen_tls_auth");
}

int32_t nycdesk_listen_tls_auth(NycdeskInstance* instance, const char* bind_addr, uint16_t port,
                                int32_t allow_control, const char* pfx_path,
                                const char* pfx_password,
                                const char* required_client_spki_pin_sha256_hex, char* out_spki_pin,
                                uint32_t out_spki_pin_capacity, const char* require_code,
                                int32_t allow_unauthenticated) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    nycdesk::transport::TlsServerIdentityOptions options;
    if (pfx_path != nullptr) {
      options.pfx_path = pfx_path;
    }
    if (pfx_password != nullptr) {
      options.pfx_password = pfx_password;
    }
    if (required_client_spki_pin_sha256_hex != nullptr) {
      options.require_client_pin_sha256_hex = required_client_spki_pin_sha256_hex;
    }
    return StartHostSession(instance->state, bind_addr, port, allow_control, &options, out_spki_pin,
                            static_cast<std::size_t>(out_spki_pin_capacity), require_code,
                            allow_unauthenticated);
  } catch (...) {
    return Fail(instance->state, NYCDESK_ERR_INTERNAL, "监听参数处理异常");
  }
}

void nycdesk_disconnect(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return;
  }
  // 置取消标志：常驻会话的 RunVideoClient 主循环下一拍退出（config.cancel 指向它），
  // 发 Bye 并关通道后 worker 收工；拨号/握手阶段的阻塞仍要等各自的 timeout 收敛。
  instance->state->cancel_requested.store(true);
  // 被控端 listen 线程阻塞在 accept 上：只有 stop_requested 能让 RunHost 收工，
  // 否则 session_finished 永远不置位、再次 listen 恒 ALREADY_RUNNING（NYCD-351 N-02）。
  instance->state->stop_requested.store(true);
  instance->state->session_running.store(false);
  {
    std::lock_guard<std::mutex> lock(instance->state->mutex);
    instance->state->session_tls = false;
    // 断开即失效：在途/待发的口令请求不能再留在内存里等一个永远不会来的 ack。
    if (instance->state->unlock != nullptr) {
      instance->state->unlock->Reset();
    }
    ResetUnlockRequestStateLocked(instance->state.get());
  }
  // 「已建立」必须在断开这一刻就落地：会话线程可能还卡在阻塞的 dial 里，
  // 而壳会立刻读这个值决定界面上是不是「已连接」。
  instance->state->session_established.store(false);
  instance->state->session_done.notify_all();
}

int32_t nycdesk_session_running(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  return instance->state->session_running.load() ? 1 : 0;
}

int32_t nycdesk_session_established(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  return instance->state->session_established.load() ? 1 : 0;
}

// TOFU 的取证动作：只问「这台信令服务器由哪张中间 CA 签发」。
//
// 与真实连接的区别（刻意如此）：不注册、不 lookup、不建会话，握完手立刻断开。
// 必须用 kIssuerCAObserved，而不是会话 SRP 专用的 kNone：正式 DialSignaling 校验中间 CA SPKI；
// 探测也必须返回同一对象，否则保存叶子 pin 后，主控与被控都会在正式信令握手时被拒绝。
// 此处只验证叶子确由所出示的中间 CA 签发，信任仍由 UI 展示给用户确认。
int32_t nycdesk_probe_signaling_pin(const char* server_host, uint16_t server_port,
                                    uint32_t timeout_ms, char* out_pin, uint32_t out_capacity) {
  if (server_host == nullptr || out_pin == nullptr || out_capacity < 65u) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  if (server_port == 0) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  out_pin[0] = '\0';

  nycdesk::transport::Endpoint endpoint{};
  const std::size_t host_len = std::strlen(server_host);
  if (host_len == 0 || host_len >= sizeof(endpoint.host)) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  std::memcpy(endpoint.host, server_host, host_len + 1u);
  endpoint.port = server_port;

  nycdesk::transport::Socket* socket = nullptr;
  std::string observed;
  const nycdesk::Status status =
      nycdesk::transport::DialTls(endpoint, std::string_view{}, timeout_ms == 0 ? 5000u : timeout_ms,
                                  &socket, nullptr, nycdesk::transport::PeerPinSubject::kIssuerCAObserved,
                                  &observed);
  if (socket != nullptr) {
    delete socket;
  }
  if (status == nycdesk::Status::ChainIncomplete) {
    // 服务器没有随叶子发送真实签发 CA：不是网络不可达，也不能退化成叶子 pin。
    return NYCDESK_ERR_UNSUPPORTED;
  }
  if (!nycdesk::IsOk(status)) {
    return ToFfi(status);
  }
  if (observed.size() != 64u) {
    return NYCDESK_ERR_IO;
  }
  std::memcpy(out_pin, observed.c_str(), observed.size() + 1u);
  return NYCDESK_OK;
}

int32_t nycdesk_peer_pin(NycdeskInstance* instance, char* out_pin, uint32_t out_capacity) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (out_pin == nullptr || out_capacity < 65u) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  // 拷贝在锁内完成：写方（会话线程）每轮建链都会覆盖，读方拿到半条新半条旧的指纹
  // 比拿不到更糟——那会把用户引到一个根本不存在的"对面身份"上。
  std::string pin;
  {
    std::lock_guard<std::mutex> lock(instance->state->mutex);
    pin = instance->state->peer_pin;
  }
  if (pin.empty()) {
    return NYCDESK_ERR_NOT_FOUND;
  }
  std::memcpy(out_pin, pin.c_str(), pin.size() + 1u);
  return NYCDESK_OK;
}

int64_t nycdesk_texture_create(NycdeskInstance* instance, int32_t width, int32_t height) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (width <= 0 || height <= 0) {
    return Fail(instance->state, NYCDESK_ERR_INVALID_ARGUMENT, "纹理尺寸必须为正");
  }
  try {
    std::lock_guard<std::mutex> lock(instance->state->mutex);
    if (instance->state->renderer != nullptr) {
      return NYCDESK_ERR_BUSY;
    }
    const int64_t token = g_next_texture_token.fetch_add(1);
    RendererHandle renderer = MakeRendererHandle(token);
    if (renderer == nullptr) {
      instance->state->last_error_code = NYCDESK_ERR_INTERNAL;
      instance->state->last_error = "无法创建纹理渲染器";
      return NYCDESK_ERR_INTERNAL;
    }
    nycdesk::media::RenderTarget target{};
    target.native_handle = static_cast<std::uint64_t>(token);
    target.width = static_cast<std::uint16_t>(width);
    target.height = static_cast<std::uint16_t>(height);
    const Status status = renderer->Init(target);
    if (!nycdesk::IsOk(status)) {
      renderer.reset();
      const int32_t code = ToFfi(status);
      instance->state->last_error_code = code;
      instance->state->last_error = "纹理初始化失败";
      return code;
    }
    instance->state->renderer = renderer;
    instance->state->texture_token = token;
    instance->state->texture_width = static_cast<std::uint32_t>(width);
    instance->state->texture_height = static_cast<std::uint32_t>(height);
    // 渲染器落帧后经既有 event callback 槽上报 FRAME_READY（payload = 真实帧宽高）。
    auto frame_ctx = std::make_shared<FrameEventCtx>();
    frame_ctx->state = instance->state;
    instance->state->frame_event_ctx = std::move(frame_ctx);
    nycdesk::ffi_platform::SetRendererFrameReadyCallback(renderer.get(), OnRendererFrameReady,
                                                         instance->state->frame_event_ctx.get());
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
  const int64_t token = instance->state->texture_token;
  uint8_t payload[8] = {0};
  std::memcpy(payload, &token, sizeof(token));  // x64 小端
  EmitEvent(instance->state, NYCDESK_EVENT_TEXTURE_READY, payload,
            static_cast<uint32_t>(sizeof(payload)));
  return token;
}

uint64_t nycdesk_texture_shared_handle(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  try {
    std::lock_guard<std::mutex> lock(instance->state->mutex);
    if (instance->state->renderer == nullptr) {
      return 0;
    }
    return nycdesk::ffi_platform::RendererSharedHandleForTest(instance->state->renderer.get());
  } catch (...) {
    return 0;
  }
}

int32_t nycdesk_texture_resize(NycdeskInstance* instance, int32_t width, int32_t height) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (width <= 0 || height <= 0) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  int64_t token = 0;
  {
    std::lock_guard<std::mutex> lock(instance->state->mutex);
    if (instance->state->renderer == nullptr) {
      return NYCDESK_ERR_NOT_FOUND;
    }
    const Status status = instance->state->renderer->Resize(static_cast<std::uint16_t>(width),
                                                            static_cast<std::uint16_t>(height));
    if (nycdesk::IsOk(status)) {
      instance->state->texture_width = static_cast<std::uint32_t>(width);
      instance->state->texture_height = static_cast<std::uint32_t>(height);
    }
    if (!nycdesk::IsOk(status)) {
      instance->state->last_error_code = ToFfi(status);
      instance->state->last_error = "纹理重建失败";
      return instance->state->last_error_code;
    }
    token = instance->state->texture_token;
  }
  uint8_t payload[8] = {0};
  std::memcpy(payload, &token, sizeof(token));
  EmitEvent(instance->state, NYCDESK_EVENT_TEXTURE_READY, payload,
            static_cast<uint32_t>(sizeof(payload)));
  return NYCDESK_OK;
}

void nycdesk_texture_release(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return;
  }
  try {
    std::lock_guard<std::mutex> lock(instance->state->mutex);
    ReleaseTexture(instance->state.get());
  } catch (...) {
  }
}

int32_t nycdesk_texture_set_engine_id(NycdeskInstance* instance, int64_t /*engine_texture_id*/) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  // no-op：FFI 不消费引擎纹理 id —— 纹理 token 才是 Dart 侧句柄，引擎 id 由 runner 的
  // RegisterTexture 返回给 Dart。保留导出只为 ABI 兼容，旧调用方仍拿到 OK。
  return NYCDESK_OK;
}

NycdeskRenderer nycdesk_renderer_create(void) {
  try {
    VideoRenderer* renderer = nullptr;
    const Status status = nycdesk::media::CreateVideoRenderer(&renderer);
    if (!nycdesk::IsOk(status) || renderer == nullptr) {
      return nullptr;
    }
    return reinterpret_cast<NycdeskRenderer>(renderer);
  } catch (...) {
    return nullptr;
  }
}

void nycdesk_renderer_destroy(NycdeskRenderer renderer) {
  if (renderer == nullptr) {
    return;
  }
  try {
    auto* self = reinterpret_cast<VideoRenderer*>(renderer);
    self->Shutdown();
    nycdesk::ffi_platform::DestroyRenderer(self);
  } catch (...) {
  }
}

NycdeskRenderer nycdesk_renderer_create_for_texture(int64_t texture_id) {
  try {
    return reinterpret_cast<NycdeskRenderer>(nycdesk::ffi_platform::CreateRendererForTexture(texture_id));
  } catch (...) {
    return nullptr;
  }
}

void nycdesk_renderer_destroy_for_texture(NycdeskRenderer renderer) {
  if (renderer == nullptr) {
    return;
  }
  try {
    nycdesk::ffi_platform::DestroyRendererForTexture(reinterpret_cast<VideoRenderer*>(renderer));
  } catch (...) {
  }
}

int32_t nycdesk_renderer_init(NycdeskRenderer renderer, int32_t width, int32_t height) {
  if (renderer == nullptr || width <= 0 || height <= 0) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    auto* self = reinterpret_cast<VideoRenderer*>(renderer);
    nycdesk::media::RenderTarget target{};
    target.width = static_cast<std::uint16_t>(width);
    target.height = static_cast<std::uint16_t>(height);
    return ToFfi(self->Init(target));
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

uint64_t nycdesk_renderer_shared_handle(NycdeskRenderer renderer) {
  if (renderer == nullptr) {
    return 0;
  }
  try {
    return nycdesk::ffi_platform::RendererSharedHandleForTest(
        reinterpret_cast<VideoRenderer*>(renderer));
  } catch (...) {
    return 0;
  }
}

int32_t nycdesk_simulate_frame(NycdeskInstance* instance, int32_t width, int32_t height) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (width <= 0 || height <= 0 || width > 4096 || height > 4096) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    RendererHandle renderer;
    {
      std::lock_guard<std::mutex> lock(instance->state->mutex);
      renderer = instance->state->renderer;
    }
    if (renderer == nullptr) {
      return NYCDESK_ERR_NOT_FOUND;
    }
    // 确定性渐变：同一尺寸每次内容一致，方便截图/回读断言。
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) *
                                     static_cast<std::size_t>(height) * 4u);
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const std::size_t offset =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
             static_cast<std::size_t>(x)) * 4u;
        pixels[offset + 0] = static_cast<std::uint8_t>(x & 0xFF);      // B
        pixels[offset + 1] = static_cast<std::uint8_t>(y & 0xFF);      // G
        pixels[offset + 2] = static_cast<std::uint8_t>((x + y) & 0xFF); // R
        pixels[offset + 3] = 255u;                                     // A
      }
    }
    nycdesk::media::FrameBuffer frame{};
    frame.data = pixels.data();
    frame.size = pixels.size();
    frame.width = static_cast<std::uint16_t>(width);
    frame.height = static_cast<std::uint16_t>(height);
    frame.stride = static_cast<std::uint32_t>(width) * 4u;
    frame.format = nycdesk::PixelFmt::BGRA8;
    // Present 内部在写完共享纹理后触发 FRAME_READY；不要在 mutex 内调用，
    // 否则 EmitEvent 会再次锁同一把 mutex 导致自锁。
    return ToFfi(renderer->Present(frame));
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_input_enable(NycdeskInstance* instance, int32_t enable) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    if (enable == 0) {
      ReleaseInput(instance->state.get());
      return NYCDESK_OK;
    }
    {
      std::lock_guard<std::mutex> lock(instance->state->mutex);
      if (instance->state->input != nullptr) {
        return NYCDESK_ERR_BUSY;
      }
    }
    LocalInputSource* raw = nullptr;
    const Status created = nycdesk::media::CreateLocalInputSource(&raw);
    if (!nycdesk::IsOk(created) || raw == nullptr) {
      return ToFfi(created);
    }
    std::shared_ptr<LocalInputSource> source(raw);
    // Start 之后采集线程可能立刻回调；持锁调用会与 sink 抢同一把锁，必须锁外启动。
    const Status started = source->Start(&InputSink, instance->state.get());
    if (!nycdesk::IsOk(started)) {
      SetError(instance->state, ToFfi(started), "本地输入采集启动失败");
      return ToFfi(started);
    }
    bool installed = false;
    {
      std::lock_guard<std::mutex> lock(instance->state->mutex);
      if (instance->state->input == nullptr) {
        instance->state->input = source;
        installed = true;
      }
    }
    if (!installed) {
      source->Stop();
      return NYCDESK_ERR_BUSY;
    }
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_input_stats(NycdeskInstance* instance, NycdeskInputStats* out) {
  if (instance == nullptr || out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  // 只写调用方声明的那部分：老调用方传旧 size 不会因为 DLL 变新而失败。
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kBaseSize =
      offsetof(NycdeskInputStats, release_all_count) + sizeof(std::uint64_t);
  if (reported < kBaseSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  std::lock_guard<std::mutex> lock(instance->state->mutex);
  const nycdesk::protocol::InputStats& stats = instance->state->input_stats;
  out->applied = stats.applied;
  out->dropped_stale = stats.dropped_stale;
  out->rejected = stats.rejected;
  out->delivery_errors = stats.delivery_errors;
  out->text_applied = stats.text_applied;
  out->text_rejected = stats.text_rejected;
  out->release_all_count = stats.release_all_count;
  constexpr std::size_t kRttEnd =
      offsetof(NycdeskInputStats, rtt_ms) + sizeof(std::uint32_t);
  if (reported >= kRttEnd) {
    out->rtt_ms = instance->state->input_rtt_ms;
  }
  return NYCDESK_OK;
}

int32_t nycdesk_input_forward_relative(NycdeskInstance* instance, int32_t enable) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    State* state = instance->state.get();
    if (enable == 0) {
      // 先关直送再停采集：反过来的话，Stop 之前最后几帧还会被直送出去。
      state->forward_relative.store(false);
      bool stop_input = false;
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->forward_relative_started_input) {
          state->forward_relative_started_input = false;
          stop_input = true;
        }
      }
      // Stop 会经 sink 回调，必须在锁外调用（回调要同一把锁）。
      if (stop_input) {
        ReleaseInput(state);
      }
      return NYCDESK_OK;
    }
    // 先置标志再启动采集：Start 之后采集线程可能立刻回调，标志晚置会丢掉头几个位移。
    state->forward_relative.store(true);
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (state->input != nullptr) {
        // 已有采集（调用方自己 enable 过）：只打开直送，不接管它的生命周期。
        return NYCDESK_OK;
      }
    }
    LocalInputSource* raw = nullptr;
    const Status created = nycdesk::media::CreateLocalInputSource(&raw);
    if (!nycdesk::IsOk(created) || raw == nullptr) {
      state->forward_relative.store(false);
      SetError(instance->state, ToFfi(created), "本地输入采集启动失败");
      return ToFfi(created);
    }
    std::shared_ptr<LocalInputSource> source(raw);
    const Status started = source->Start(&InputSink, state);
    if (!nycdesk::IsOk(started)) {
      state->forward_relative.store(false);
      SetError(instance->state, ToFfi(started), "本地输入采集启动失败");
      return ToFfi(started);
    }
    bool installed = false;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (state->input == nullptr) {
        state->input = source;
        state->forward_relative_started_input = true;
        installed = true;
      }
    }
    if (!installed) {
      source->Stop();
    }
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

void nycdesk_input_release_all(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return;
  }
  std::shared_ptr<LocalInputSource> source;
  {
    std::lock_guard<std::mutex> lock(instance->state->mutex);
    source = instance->state->input;
  }
  // ReleaseAll 会经 sink 回调，不能在持锁时调用（回调本身需要同一把锁）。
  if (source != nullptr) {
    source->ReleaseAll();
  }
}

int32_t nycdesk_input_capturing(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  std::shared_ptr<LocalInputSource> source;
  {
    std::lock_guard<std::mutex> lock(instance->state->mutex);
    source = instance->state->input;
  }
  return source != nullptr && source->capturing() ? 1 : 0;
}

int32_t nycdesk_send_input(NycdeskInstance* instance, int32_t kind, uint16_t x_norm,
                           uint16_t y_norm, int32_t dx, int32_t dy, int32_t button, int32_t down,
                           int32_t wheel, uint32_t scan_code, uint32_t modifiers) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  // 字段越界必须在构造 protocol::Input 前拒绝：枚举越界会产生非法 wire 名；
  // 数值越界会在赋值到窄字段时静默截断（uint32->uint16 / int32->int16）。
  // 与头文件/docs 契约「字段越界 -> INVALID_ARGUMENT」一一对应。
  if (kind < 0 || kind > static_cast<int32_t>(nycdesk::protocol::InputKind::ReleaseAll) ||
      button < 0 || button > static_cast<int32_t>(nycdesk::protocol::MouseButton::X2) ||
      x_norm > 10000u || y_norm > 10000u ||
      wheel < static_cast<int32_t>(std::numeric_limits<std::int16_t>::min()) ||
      wheel > static_cast<int32_t>(std::numeric_limits<std::int16_t>::max()) ||
      scan_code > static_cast<std::uint32_t>(std::numeric_limits<std::uint16_t>::max()) ||
      modifiers > static_cast<std::uint32_t>(std::numeric_limits<std::uint16_t>::max())) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  std::shared_ptr<nycdesk::session::InputInjector> injector;
  std::uint32_t target_display = 0;
  {
    std::lock_guard<std::mutex> lock(instance->state->mutex);
    if (!instance->state->session_running.load() || instance->state->injector == nullptr) {
      return NYCDESK_ERR_NOT_FOUND;
    }
    injector = instance->state->injector;
    target_display = instance->state->selected_display;
  }
  nycdesk::protocol::Input event{};
  event.kind = static_cast<nycdesk::protocol::InputKind>(kind);
  event.x_norm = x_norm;
  event.y_norm = y_norm;
  event.dx = dx;
  event.dy = dy;
  event.button = static_cast<nycdesk::protocol::MouseButton>(button);
  event.down = down != 0;
  event.wheel = static_cast<std::int16_t>(wheel);
  event.scan_code = static_cast<std::uint16_t>(scan_code);
  event.modifiers = static_cast<std::uint16_t>(modifiers);
  // v1.12：坐标属于哪块屏。多屏主机上这一位错了，整条鼠标链就落在另一块屏上，
  // 而画面里看不出来（用户只会觉得「点了没反应」）。
  event.display_id = target_display;
  injector->Push(std::move(event));
  return NYCDESK_OK;
}

int32_t nycdesk_select_display(NycdeskInstance* instance, uint32_t display_id) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  // 媒体头里的 display_id 是 u16：更大的值在线上根本表达不出来，早拒绝比晚截断好。
  if (display_id > 0xFFFFu) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  std::shared_ptr<nycdesk::session::DisplayTarget> target;
  {
    std::lock_guard<std::mutex> lock(instance->state->mutex);
    if (!instance->state->session_running.load() || instance->state->injector == nullptr) {
      return NYCDESK_ERR_NOT_FOUND;
    }
    instance->state->selected_display = display_id;
    target = instance->state->display_target;
  }
  // 采集目标的切换由会话线程发 session.start 完成（DisplayTarget 只挂「待发」标志，
  // 连点两次屏表也只发最后一块屏）。没有 target 说明这不是常驻会话 —— 上面已经挡掉了。
  if (target != nullptr) {
    target->Set(display_id);
  }
  return NYCDESK_OK;
}

int32_t nycdesk_displays(NycdeskInstance* instance, NycdeskDisplayInfo* out, uint32_t capacity,
                        uint32_t* count) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (count == nullptr || (out == nullptr && capacity > 0u)) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  std::vector<nycdesk::protocol::Display> displays;
  {
    std::lock_guard<std::mutex> lock(instance->state->mutex);
    displays = instance->state->remote_displays;
  }
  *count = static_cast<uint32_t>(displays.size());
  const uint32_t writable = capacity < *count ? capacity : *count;
  for (uint32_t index = 0; index < writable; ++index) {
    const nycdesk::protocol::Display& source = displays[index];
    NycdeskDisplayInfo& target = out[index];
    target.id = source.id;
    target.x = source.x;
    target.y = source.y;
    target.width = source.width;
    target.height = source.height;
    target.scale = source.scale;
    // 协议里没有 primary 字段：三端一律用虚拟桌面原点判主屏（主屏 rcMonitor 恒从 (0,0) 起）。
    target.primary = (source.x == 0 && source.y == 0) ? 1 : 0;
  }
  return NYCDESK_OK;
}

int32_t nycdesk_send_text(NycdeskInstance* instance, const char* utf8, uint32_t utf8_len,
                          uint32_t replace_len, uint32_t covered_key) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  // NULL + 非零长度是真错误（调用方算错了指针）；NULL + 0 长度是合法的"空文本"，
  // 直接接受并由上层忽略（协议里空串就是无操作）。这里只拦前者。
  if (utf8 == nullptr && utf8_len > 0) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  // 单条上限：文本是整段发送，几 KB 已经够长；允许任意长度只会让一次误传
  // 把发送队列全部占满（一次大文本会挤掉后续所有输入）。
  if (utf8_len > kMaxTextBytes) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  if (utf8 != nullptr && utf8_len > 0 &&
      !nycdesk::json::IsValidUtf8(std::string_view(utf8, utf8_len))) {
    // 不静默替换成 U+FFFD：乱码比报错更难排查，调用方应该知道自己给了坏数据。
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  std::shared_ptr<nycdesk::session::InputInjector> injector;
  {
    std::lock_guard<std::mutex> lock(instance->state->mutex);
    if (!instance->state->session_running.load() || instance->state->injector == nullptr) {
      return NYCDESK_ERR_NOT_FOUND;
    }
    injector = instance->state->injector;
  }
  nycdesk::protocol::Text event{};
  if (utf8 != nullptr && utf8_len > 0) {
    event.text.assign(utf8, utf8_len);
  }
  event.replace_len = replace_len;
  // 去重凭据是扫描码（u16）。超出范围说明调用方算错了字段，宁可直接拒收也不截断成
  // 另一个键的扫描码 —— 截断后的去重会拿错键比对，误判的后果是吞掉用户真正要的字。
  if (covered_key > 0xFFFFu) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  event.covered_key = static_cast<std::uint16_t>(covered_key);
  // 队满不丢旧项：文本没有配对语义，丢一次就是永久缺字。返回 BUSY 让调用方重试
  // （复用既有错误码而不是新造一个：语义就是"暂时忙，稍后再试"，Dart 侧已有映射，
  // 不需要为一条错误路径扩散改动面）。
  if (!injector->PushText(std::move(event))) {
    return NYCDESK_ERR_BUSY;
  }
  return NYCDESK_OK;
}

}  // extern "C"


namespace {

// 拿桥：调用方随后只调它的线程安全 Request*（内部互斥），不碰会话线程状态。
// 会话没在跑时返回空：桥在会话结束后仍挂在 State 上，但请求入队也永远等不到应答
// （NYCD-351 N-18）。
std::shared_ptr<nycdesk::session::FileManagerBridge> FileManagerBridgeOf(
    const std::shared_ptr<State>& state) {
  if (!state->session_running.load()) {
    return nullptr;
  }
  std::lock_guard<std::mutex> lock(state->mutex);
  return state->file_manager;
}

std::shared_ptr<nycdesk::session::FileTransferBridge> FileTransfer(const std::shared_ptr<State>& state) {
  std::lock_guard<std::mutex> lock(state->mutex);
  return state->file_transfer;
}

// 线程私有副本：与 nycdesk_last_error 同一条纪律（指针在下一次同线程调用后失效）。
const char* TransferString(const std::shared_ptr<State>& state, const std::string& value) {
  std::lock_guard<std::mutex> lock(state->mutex);
  thread_local std::string buffer;
  buffer = value;
  return buffer.c_str();
}

}  // namespace

// 剪贴板桥的取用口（v1.27）。**必须**放在 extern "C" 之外：C 链接的函数不许返回
// C++ 类类型（MSVC C4190，/W4 /WX 下直接失败），而它返回的是 shared_ptr。
namespace {

std::shared_ptr<nycdesk::session::ClipboardBridge> ClipboardBridgeOf(
    const std::shared_ptr<State>& state) {
  std::lock_guard<std::mutex> lock(state->mutex);
  return state->clipboard;
}

std::shared_ptr<nycdesk::session::RecordingControl> RecordingControlOf(
    const std::shared_ptr<State>& state) {
  std::lock_guard<std::mutex> lock(state->mutex);
  return state->recording_control;
}

std::shared_ptr<nycdesk::media::H264Recorder> RecordingRecorderOf(
    const std::shared_ptr<State>& state, int32_t kind) {
  if (kind != NYCDESK_RECORD_KIND_SCREEN && kind != NYCDESK_RECORD_KIND_CAMERA) {
    return nullptr;
  }
  const std::shared_ptr<nycdesk::session::RecordingControl> control =
      RecordingControlOf(state);
  return control == nullptr ? nullptr : control->recorder(kind);
}

}  // namespace

extern "C" {
// ---------------------------------------------------------------------------
// v1.20 摄像头入口
// ---------------------------------------------------------------------------
//
// 这一组只做三件事：把请求登记进 CameraControl（真正的发送在会话线程）、
// 把快照读出来、把摄像头纹理的句柄交给壳。状态判定全在被控端（camera_session），
// 本层不许自己推断 "denied" 或 "error"。

int32_t nycdesk_camera_available(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    // 两个条件都要：通道挂了（常驻会话）**且**线程在跑。只有前者时用户会在
    // 会话未建立时看到一个按下去没反应的开关。
    return (state->camera_control != nullptr && state->session_running.load()) ? 1 : 0;
  } catch (...) {
    return 0;
  }
}

int32_t nycdesk_camera_start(NycdeskInstance* instance, const char* camera_id, int32_t width,
                             int32_t height, int32_t fps, int32_t kbps) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  // 尺寸与帧率是 uint16、码率是 uint32：越界在这里拒，而不是截断成一个用户
  // 没要求过的规格（截断后界面显示的值会对不上实际流）。
  if (width <= 0 || height <= 0 || fps <= 0 || kbps <= 0 || width > 0xFFFF || height > 0xFFFF ||
      fps > 0xFFFF) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::session::CameraControl> control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      control = state->camera_control;
      if (control == nullptr) {
        // 一次性会话没有摄像头通道：如实说"这条路径不支持"，不假装排了队。
        state->last_error_code = NYCDESK_ERR_UNSUPPORTED;
        state->last_error = "本会话没有摄像头通道（需要常驻会话）";
        return NYCDESK_ERR_UNSUPPORTED;
      }
      state->camera_state = NYCDESK_CAMERA_STATE_STARTING;
      state->camera_message.clear();
      state->camera_occluded = false;
    }
    nycdesk::session::CameraRequest request{};
    request.start = true;
    if (camera_id != nullptr) {
      request.camera_id = camera_id;
    }
    request.width = static_cast<std::uint16_t>(width);
    request.height = static_cast<std::uint16_t>(height);
    request.fps = static_cast<std::uint16_t>(fps);
    request.kbps = static_cast<std::uint32_t>(kbps);
    control->RequestStart(request);
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_camera_stop(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::session::CameraControl> control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      control = state->camera_control;
    }
    if (control == nullptr) {
      return NYCDESK_ERR_UNSUPPORTED;
    }
    // 只有真的在跑才发 stop：关一个没开的摄像头不该在线上多出一条消息，
    // 也不该把状态从 denied 抹成 OFF（用户还没看到那条拒绝的说明）。
    control->RequestStop();
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_camera_status(NycdeskInstance* instance, NycdeskCameraStatus* out) {
  if (instance == nullptr || out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kMinimumSize =
      offsetof(NycdeskCameraStatus, fps) + sizeof(std::uint32_t);
  if (reported < kMinimumSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    out->state = state->camera_state;
    out->frames = static_cast<std::uint32_t>(state->camera_frames);
    out->width = state->camera_stream_width;
    out->height = state->camera_stream_height;
    out->fps = state->camera_stream_fps;
    constexpr std::size_t kOccludedOffset = offsetof(NycdeskCameraStatus, occluded);
    if (reported >= kOccludedOffset + sizeof(out->occluded)) {
      out->occluded = state->camera_occluded ? 1 : 0;
    }
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_audio_available(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    // 两个条件缺一不可：请求通道挂上了（常驻会话）+ 本构建有播放后端。
    // 没有后者时"听得到"这件事根本不存在，给一个按钮只会让用户对着静默反复点。
    return (state->audio_control != nullptr && state->session_running.load() &&
            state->audio_playback != nullptr)
               ? 1
               : 0;
  } catch (...) {
    return 0;
  }
}

int32_t nycdesk_audio_start(NycdeskInstance* instance, const char* audio_id, int32_t kbps) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (kbps < 0) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::session::AudioControl> control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      control = state->audio_control;
      if (control == nullptr) {
        state->last_error_code = NYCDESK_ERR_UNSUPPORTED;
        state->last_error = "本会话没有声音通道（需要常驻会话）";
        return NYCDESK_ERR_UNSUPPORTED;
      }
      // 只登记"正在启动"：真实结论要等对端回 audio_state（denied/no_device 都在那里）。
      state->audio_state = NYCDESK_AUDIO_STATE_STARTING;
      state->audio_error = NYCDESK_AUDIO_ERR_NONE;
      state->audio_message.clear();
    }
    nycdesk::session::AudioRequest request{};
    request.start = true;
    request.audio_id = audio_id != nullptr ? audio_id : "";
    request.kbps = kbps > 0 ? static_cast<std::uint32_t>(kbps) : 0u;
    control->RequestStart(request);
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

/* v1.30（PR-2，NYCD-433）：带 source 的开声音。与 nycdesk_audio_start 同一条入队路径，
   多带一个源类型（0 = 麦克风，1 = 扬声器 loopback）。 */
int32_t nycdesk_audio_start_ex(NycdeskInstance* instance, const char* audio_id, int32_t kbps,
                               int32_t source) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (kbps < 0 || (source != 0 && source != 1)) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::session::AudioControl> control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      control = state->audio_control;
      if (control == nullptr) {
        state->last_error_code = NYCDESK_ERR_UNSUPPORTED;
        state->last_error = "本会话没有声音通道（需要常驻会话）";
        return NYCDESK_ERR_UNSUPPORTED;
      }
      // 只登记"正在启动"：真实结论要等对端回 audio_state（denied/no_device 都在那里）。
      state->audio_state = NYCDESK_AUDIO_STATE_STARTING;
      state->audio_error = NYCDESK_AUDIO_ERR_NONE;
      state->audio_message.clear();
    }
    nycdesk::session::AudioRequest request{};
    request.start = true;
    request.audio_id = audio_id != nullptr ? audio_id : "";
    request.kbps = kbps > 0 ? static_cast<std::uint32_t>(kbps) : 0u;
    request.source = source;
    control->RequestStart(request);
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_audio_stop(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::session::AudioControl> control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      control = state->audio_control;
      if (control == nullptr) {
        return NYCDESK_ERR_UNSUPPORTED;
      }
    }
    control->RequestStop();
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_audio_status(NycdeskInstance* instance, NycdeskAudioStatus* out) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  // 结构体只在末尾追加字段：按 offsetof 前缀阈值判最小尺寸，旧调用方不会因 DLL 变新失败。
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kBaseSize =
      offsetof(NycdeskAudioStatus, error_code) + sizeof(std::int32_t);
  if (reported < kBaseSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    out->state = state->audio_state;
    out->error_code = state->audio_error;
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

const char* nycdesk_audio_message(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    thread_local std::string buffer;
    buffer = state->audio_message;
    return buffer.c_str();
  } catch (...) {
    return "";
  }
}

int32_t nycdesk_host_audio_available(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    // 与声音的判据分开：本端没有播放设备照样可以请对端静音（这是那条链路唯一的用处）。
    return (state->host_audio_control != nullptr && state->session_running.load()) ? 1 : 0;
  } catch (...) {
    return 0;
  }
}

int32_t nycdesk_host_audio_set_mute(NycdeskInstance* instance, int32_t muted) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::session::HostAudioControl> control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      control = state->host_audio_control;
      if (control == nullptr) {
        state->last_error_code = NYCDESK_ERR_UNSUPPORTED;
        state->last_error = "本会话没有静音通道（需要常驻会话）";
        return NYCDESK_ERR_UNSUPPORTED;
      }
      // ★ 这里**不**改 any muted/ok 字段：真实状态只能由 host_audio_state 回来。
    }
    control->RequestMute(muted != 0);
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

/* 画面开关（schema_rev 36，NYCD-433 任务 B；v1.29 加 detail）：只入队，与会话线程解耦。
   enabled=false 请被控端停采停编停发（键鼠不受影响）；true 恢复并补关键帧。 */
int32_t nycdesk_video_enable(NycdeskInstance* instance, int32_t enabled, const char* detail) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::session::VideoEnableControl> control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      control = state->video_enable_control;
      if (control == nullptr) {
        state->last_error_code = NYCDESK_ERR_UNSUPPORTED;
        state->last_error = "本会话没有画面开关通道（需要常驻会话）";
        return NYCDESK_ERR_UNSUPPORTED;
      }
    }
    control->Set(enabled != 0, detail != nullptr ? std::string_view(detail) : std::string_view());
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_host_audio_status(NycdeskInstance* instance, NycdeskHostAudioStatus* out) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kBaseSize =
      offsetof(NycdeskHostAudioStatus, error_code) + sizeof(std::int32_t);
  if (reported < kBaseSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    out->have_state = state->host_audio_have_state;
    out->ok = state->host_audio_ok;
    out->muted = state->host_audio_muted;
    out->error_code = state->host_audio_error;
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

const char* nycdesk_host_audio_message(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    thread_local std::string buffer;
    buffer = state->host_audio_message;
    return buffer.c_str();
  } catch (...) {
    return "";
  }
}

int32_t nycdesk_privacy_screen_available(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    return (state->privacy_screen != nullptr && state->session_running.load()) ? 1 : 0;
  } catch (...) {
    return 0;
  }
}

int32_t nycdesk_privacy_screen_set(NycdeskInstance* instance, int32_t enabled) {
  return nycdesk_privacy_screen_set_ex(instance, enabled, 0);
}

int32_t nycdesk_privacy_screen_set_ex(NycdeskInstance* instance, int32_t enabled,
                                      int32_t block_input) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::session::PrivacyScreenClient> control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      control = state->privacy_screen;
      if (control == nullptr) {
        state->last_error_code = NYCDESK_ERR_UNSUPPORTED;
        state->last_error = "本会话没有隐私屏通道（需要常驻会话）";
        return NYCDESK_ERR_UNSUPPORTED;
      }
      // ★ 这里**不**改 enabled/ok/input_blocked 字段：真实状态只能由 privacy_screen_ack 回来。
    }
    control->Request(enabled != 0, block_input != 0);
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_privacy_screen_status(NycdeskInstance* instance,
                                      NycdeskPrivacyScreenStatus* out) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kBaseSize =
      offsetof(NycdeskPrivacyScreenStatus, error_code) + sizeof(std::int32_t);
  if (reported < kBaseSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    out->have_state = state->privacy_have_state;
    out->ok = state->privacy_ok;
    out->enabled = state->privacy_enabled;
    out->capture_excluded = state->privacy_capture_excluded;
    out->error_code = state->privacy_error;
    if (reported >= offsetof(NycdeskPrivacyScreenStatus, seq) + sizeof(std::uint32_t)) {
      out->seq = state->privacy_seq;
    }
    if (reported >= offsetof(NycdeskPrivacyScreenStatus, pending) + sizeof(std::int32_t)) {
      out->pending = state->privacy_pending;
    }
    if (reported >= offsetof(NycdeskPrivacyScreenStatus, input_blocked) + sizeof(std::int32_t)) {
      out->input_blocked = state->privacy_input_blocked;
    }
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

const char* nycdesk_privacy_screen_message(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    thread_local std::string buffer;
    buffer = state->privacy_message;
    return buffer.c_str();
  } catch (...) {
    return "";
  }
}

int32_t nycdesk_lock_screen_available(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    return (state->lock_screen != nullptr && state->session_running.load()) ? 1 : 0;
  } catch (...) {
    return 0;
  }
}

int32_t nycdesk_lock_screen_set(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::session::LockScreenClient> control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      control = state->lock_screen;
      if (control == nullptr || !state->session_running.load()) {
        state->last_error_code = NYCDESK_ERR_UNSUPPORTED;
        state->last_error = "本会话没有锁屏远端通道（需要常驻会话在运行）";
        return NYCDESK_ERR_UNSUPPORTED;
      }
      // ★ 这里**不**改 locked/ok 字段：真实状态只能由 lock_screen_ack 回来。
    }
    if (!control->Request()) {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->last_error_code = NYCDESK_ERR_BUSY;
      state->last_error = "远端已锁屏或锁屏请求在途";
      return NYCDESK_ERR_BUSY;
    }
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_lock_screen_status(NycdeskInstance* instance, NycdeskLockState* out) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kBaseSize = offsetof(NycdeskLockState, error_code) + sizeof(std::int32_t);
  if (reported < kBaseSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    out->have_state = state->lock_have_state;
    out->ok = state->lock_ok;
    out->locked = state->lock_locked;
    out->lock_error = state->lock_error;
    out->error_code = state->lock_error_code;
    if (reported >= offsetof(NycdeskLockState, seq) + sizeof(std::uint32_t)) {
      out->seq = state->lock_seq;
    }
    if (reported >= offsetof(NycdeskLockState, pending) + sizeof(std::int32_t)) {
      out->pending = state->lock_pending;
    }
    if (reported >= offsetof(NycdeskLockState, have_lock_state) + sizeof(std::int32_t)) {
      out->have_lock_state = state->lock_have_lock_state;
    }
    if (reported >= offsetof(NycdeskLockState, lock_state_seq) + sizeof(std::uint32_t)) {
      out->lock_state_seq = state->lock_state_seq;
    }
    if (reported >= offsetof(NycdeskLockState, lock_share_state) + sizeof(std::int32_t)) {
      out->lock_share_state = state->lock_share_state;
    }
    if (reported >= offsetof(NycdeskLockState, lock_share_reason) + sizeof(std::int32_t)) {
      out->lock_share_reason = state->lock_share_reason;
    }
    if (reported >= offsetof(NycdeskLockState, lock_share_seq) + sizeof(std::uint32_t)) {
      out->lock_share_seq = state->lock_share_seq;
    }
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

const char* nycdesk_lock_screen_message(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    thread_local std::string buffer;
    buffer = state->lock_message;
    return buffer.c_str();
  } catch (...) {
    return "";
  }
}

int32_t nycdesk_unlock_service_available(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    return (state->unlock_service != nullptr && state->session_running.load()) ? 1 : 0;
  } catch (...) {
    return 0;
  }
}

int32_t nycdesk_unlock_service_get(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::session::UnlockServiceClient> control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      control = state->unlock_service;
      if (control == nullptr || !state->session_running.load()) {
        state->last_error_code = NYCDESK_ERR_UNSUPPORTED;
        state->last_error = "本会话没有解锁服务通道（需要常驻会话在运行）";
        return NYCDESK_ERR_UNSUPPORTED;
      }
      // ★ 这里**不**改 running/available 字段：真实状态只能由 unlock_service_state 回来。
    }
    if (!control->RequestGet()) {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->last_error_code = NYCDESK_ERR_BUSY;
      state->last_error = "解锁服务请求在途";
      return NYCDESK_ERR_BUSY;
    }
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_unlock_service_set(NycdeskInstance* instance, int32_t enabled) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::session::UnlockServiceClient> control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      control = state->unlock_service;
      if (control == nullptr || !state->session_running.load()) {
        state->last_error_code = NYCDESK_ERR_UNSUPPORTED;
        state->last_error = "本会话没有解锁服务通道（需要常驻会话在运行）";
        return NYCDESK_ERR_UNSUPPORTED;
      }
      // ★ 这里**不**改 running/available 字段：真实状态只能由 unlock_service_state 回来。
    }
    if (!control->RequestSet(enabled != 0)) {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->last_error_code = NYCDESK_ERR_BUSY;
      state->last_error = "解锁服务请求在途";
      return NYCDESK_ERR_BUSY;
    }
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_unlock_service_status(NycdeskInstance* instance,
                                      NycdeskUnlockServiceStatus* out) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kBaseSize =
      offsetof(NycdeskUnlockServiceStatus, error_code) + sizeof(std::int32_t);
  if (reported < kBaseSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    out->have_state = state->unlock_have_state;
    out->running = state->unlock_running;
    out->available = state->unlock_available;
    out->error_code = state->unlock_error_code;
    if (reported >= offsetof(NycdeskUnlockServiceStatus, seq) + sizeof(std::uint32_t)) {
      out->seq = state->unlock_seq;
    }
    if (reported >= offsetof(NycdeskUnlockServiceStatus, pending) + sizeof(std::int32_t)) {
      out->pending = state->unlock_pending;
    }
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

const char* nycdesk_unlock_service_message(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    thread_local std::string buffer;
    buffer = state->unlock_message;
    return buffer.c_str();
  } catch (...) {
    return "";
  }
}

int32_t nycdesk_unlock_available(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    return (state->unlock != nullptr && state->session_running.load() && state->session_tls) ? 1 : 0;
  } catch (...) {
    return 0;
  }
}

int32_t nycdesk_unlock_send(NycdeskInstance* instance, const uint8_t* password_utf8, uint32_t len,
                            uint32_t* out_seq) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::session::UnlockClient> control;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      control = state->unlock;
      if (control == nullptr || !state->session_running.load()) {
        state->last_error_code = NYCDESK_ERR_UNSUPPORTED;
        state->last_error = "本会话没有远程解锁通道（需要常驻会话在运行）";
        return NYCDESK_ERR_UNSUPPORTED;
      }
      // 明文会话 fail-closed：即使开发环境设了 NYCDESK_ALLOW_PLAINTEXT=1，口令也不出门。
      if (!state->session_tls) {
        state->last_error_code = NYCDESK_ERR_UNSUPPORTED;
        state->last_error = "明文会话不允许发送口令；请使用 TLS 会话";
        return NYCDESK_ERR_UNSUPPORTED;
      }
    }
    const auto fail_invalid = [&state](const char* message) {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->last_error_code = NYCDESK_ERR_INVALID_ARGUMENT;
      state->last_error = message;
      return NYCDESK_ERR_INVALID_ARGUMENT;
    };
    if (out_seq == nullptr || password_utf8 == nullptr) {
      return fail_invalid("解锁参数无效（指针为空）");
    }
    if (len == 0) {
      return fail_invalid("口令为空");
    }
    if (len > nycdesk::session::UnlockClient::kMaxPasswordBytes) {
      return fail_invalid("口令过长（最多 256 字节）");
    }
    if (std::memchr(password_utf8, 0, len) != nullptr) {
      return fail_invalid("口令包含不支持的字符（NUL）");
    }
    if (!nycdesk::json::IsValidUtf8(
            std::string_view(reinterpret_cast<const char*>(password_utf8), len))) {
      return fail_invalid("口令不是合法的 UTF-8");
    }
    // 拷贝进 std::string 交给 UnlockClient；局部副本在返回前清零（成功/失败都清）。
    std::string local(reinterpret_cast<const char*>(password_utf8), len);
    std::uint32_t seq = 0;
    const bool accepted = control->Request(std::move(local), &seq);
    nycdesk::SecureZeroString(&local);
    if (!accepted) {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->last_error_code = NYCDESK_ERR_BUSY;
      state->last_error = "上一次解锁请求还在等待回应";
      return NYCDESK_ERR_BUSY;
    }
    *out_seq = seq;
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_unlock_status(NycdeskInstance* instance, NycdeskUnlockState* out) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kBaseSize = offsetof(NycdeskUnlockState, error_code) + sizeof(std::int32_t);
  if (reported < kBaseSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    // 以 UnlockClient 快照为唯一真相：pending 在 Request 入队后立刻为 true（不等 ack
    // 回调），重置/断开后全零。缓存的 unlock_ack_* 只用于事件 payload，不能拿来读状态。
    const nycdesk::session::UnlockClient::Snapshot snapshot =
        state->unlock != nullptr ? state->unlock->snapshot()
                                 : nycdesk::session::UnlockClient::Snapshot{};
    out->have_state = snapshot.have_state ? 1 : 0;
    out->ok = snapshot.ok ? 1 : 0;
    out->error_code = static_cast<int32_t>(snapshot.error_code);
    if (reported >= offsetof(NycdeskUnlockState, seq) + sizeof(std::uint32_t)) {
      out->seq = snapshot.seq;
    }
    if (reported >= offsetof(NycdeskUnlockState, pending) + sizeof(std::int32_t)) {
      out->pending = snapshot.pending ? 1 : 0;
    }
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

const char* nycdesk_unlock_message(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    thread_local std::string buffer;
    buffer = state->unlock != nullptr ? state->unlock->snapshot().message : std::string();
    return buffer.c_str();
  } catch (...) {
    return "";
  }
}

const char* nycdesk_camera_message(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    thread_local std::string buffer;
    buffer = state->camera_message;
    return buffer.c_str();
  } catch (...) {
    return "";
  }
}

int64_t nycdesk_camera_texture_create(NycdeskInstance* instance, int32_t width, int32_t height) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (width <= 0 || height <= 0) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->camera_renderer != nullptr) {
      return NYCDESK_ERR_BUSY;
    }
    const int64_t token = g_next_texture_token.fetch_add(1);
    RendererHandle renderer = MakeRendererHandle(token);
    if (renderer == nullptr) {
      state->last_error_code = NYCDESK_ERR_INTERNAL;
      state->last_error = "无法创建摄像头纹理渲染器";
      return NYCDESK_ERR_INTERNAL;
    }
    nycdesk::media::RenderTarget target{};
    target.native_handle = static_cast<std::uint64_t>(token);
    target.width = static_cast<std::uint16_t>(width);
    target.height = static_cast<std::uint16_t>(height);
    const Status status = renderer->Init(target);
    if (!nycdesk::IsOk(status)) {
      renderer.reset();
      const int32_t code = ToFfi(status);
      state->last_error_code = code;
      state->last_error = "摄像头纹理初始化失败";
      return code;
    }
    auto frame_ctx = std::make_shared<FrameEventCtx>();
    frame_ctx->state = state;
    nycdesk::ffi_platform::SetRendererFrameReadyCallback(renderer.get(), OnCameraFrameReady,
                                                         frame_ctx.get());
    state->camera_renderer = std::move(renderer);
    state->camera_frame_ctx = std::move(frame_ctx);
    state->camera_frame_width = 0;
    state->camera_frame_height = 0;
    return token;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

uint64_t nycdesk_camera_texture_shared_handle(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->camera_renderer == nullptr) {
      return 0;
    }
    return nycdesk::ffi_platform::RendererSharedHandleForTest(state->camera_renderer.get());
  } catch (...) {
    return 0;
  }
}

void nycdesk_camera_texture_release(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    RendererHandle renderer;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      renderer = state->camera_renderer;
      state->camera_renderer.reset();
      state->camera_frame_width = 0;
      state->camera_frame_height = 0;
    }
    if (renderer != nullptr) {
      // 先摘回调再释放：否则在途的那一帧会 markFrame 一个已被引擎注销的纹理。
      nycdesk::ffi_platform::SetRendererFrameReadyCallback(renderer.get(), nullptr, nullptr);
    }
    std::lock_guard<std::mutex> lock(state->mutex);
    state->camera_frame_ctx.reset();
  } catch (...) {
  }
}

// ---------------------------------------------------------------------------
// v1.16 文件互传入口
// ---------------------------------------------------------------------------


int32_t nycdesk_transfer_available(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  const std::shared_ptr<State> state = instance->state;
  if (!FileTransfer(state)) {
    return 0;
  }
  return state->session_running.load() ? 1 : 0;
}

int32_t nycdesk_transfer_send(NycdeskInstance* instance, const char* path, uint32_t* out_id) {
  if (instance == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  if (path == nullptr || path[0] == '\0') {
    return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的文件路径");
  }
  const std::shared_ptr<nycdesk::session::FileTransferBridge> bridge = FileTransfer(state);
  if (!bridge) {
    return Fail(state, NYCDESK_ERR_NO_INSTANCE, "文件通道未挂载（需要常驻会话）");
  }
  try {
    const std::uint32_t id = bridge->RequestSend(std::string(path));
    if (out_id != nullptr) {
      *out_id = id;
    }
  } catch (...) {
    return Fail(state, NYCDESK_ERR_INTERNAL, "文件发送请求失败");
  }
  return NYCDESK_OK;
}

int32_t nycdesk_transfer_send_to(NycdeskInstance* instance, const char* path,
                                 const char* target_dir, const char* name, uint32_t* out_id) {
  if (instance == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  if (path == nullptr || path[0] == '\0') {
    return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的文件路径");
  }
  const std::shared_ptr<nycdesk::session::FileTransferBridge> bridge = FileTransfer(state);
  if (!bridge) {
    return Fail(state, NYCDESK_ERR_NO_INSTANCE, "文件通道未挂载（需要常驻会话）");
  }
  try {
    const std::uint32_t id = bridge->RequestSend(
        std::string(path), target_dir == nullptr ? std::string() : std::string(target_dir),
        name == nullptr ? std::string() : std::string(name));
    if (id == 0) {
      return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的文件路径");
    }
    if (out_id != nullptr) {
      *out_id = id;
    }
  } catch (...) {
    return Fail(state, NYCDESK_ERR_INTERNAL, "文件发送请求失败");
  }
  return NYCDESK_OK;
}

int32_t nycdesk_file_get(NycdeskInstance* instance, const char* path, uint64_t offset) {
  if (instance == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  if (path == nullptr || path[0] == '\0') {
    return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的远端路径");
  }
  const std::shared_ptr<nycdesk::session::FileTransferBridge> bridge = FileTransfer(state);
  if (!bridge) {
    return Fail(state, NYCDESK_ERR_NO_INSTANCE, "文件通道未挂载（需要常驻会话）");
  }
  try {
    if (bridge->RequestGet(std::string(path), offset) ==
        nycdesk::session::FileTransferBridge::kNoTransferId) {
      return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的远端路径");
    }
  } catch (...) {
    return Fail(state, NYCDESK_ERR_INTERNAL, "文件下载请求失败");
  }
  return NYCDESK_OK;
}

int32_t nycdesk_transfer_accept(NycdeskInstance* instance, uint32_t id, const char* directory) {
  if (instance == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  if (id == 0 || directory == nullptr || directory[0] == '\0') {
    return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的接受参数");
  }
  const std::shared_ptr<nycdesk::session::FileTransferBridge> bridge = FileTransfer(state);
  if (!bridge) {
    return Fail(state, NYCDESK_ERR_NO_INSTANCE, "文件通道未挂载（需要常驻会话）");
  }
  try {
    if (!bridge->RequestAccept(id, std::string(directory))) {
      return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "没有这条待接收的文件");
    }
  } catch (...) {
    return Fail(state, NYCDESK_ERR_INTERNAL, "接受文件失败");
  }
  return NYCDESK_OK;
}

int32_t nycdesk_transfer_reject(NycdeskInstance* instance, uint32_t id) {
  if (instance == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  if (id == 0) {
    return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的拒绝参数");
  }
  const std::shared_ptr<nycdesk::session::FileTransferBridge> bridge = FileTransfer(state);
  if (!bridge) {
    return Fail(state, NYCDESK_ERR_NO_INSTANCE, "文件通道未挂载（需要常驻会话）");
  }
  try {
    bridge->RequestReject(id);
  } catch (...) {
    return Fail(state, NYCDESK_ERR_INTERNAL, "拒绝文件失败");
  }
  return NYCDESK_OK;
}

int32_t nycdesk_transfer_cancel(NycdeskInstance* instance, uint32_t id) {
  if (instance == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  if (id == 0) {
    return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的取消参数");
  }
  const std::shared_ptr<nycdesk::session::FileTransferBridge> bridge = FileTransfer(state);
  if (!bridge) {
    return Fail(state, NYCDESK_ERR_NO_INSTANCE, "文件通道未挂载（需要常驻会话）");
  }
  try {
    bridge->RequestCancel(id);
  } catch (...) {
    return Fail(state, NYCDESK_ERR_INTERNAL, "取消文件传输失败");
  }
  return NYCDESK_OK;
}

int32_t nycdesk_transfer_pause(NycdeskInstance* instance, uint32_t id) {
  if (instance == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  if (id == 0) {
    return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的暂停参数");
  }
  const std::shared_ptr<nycdesk::session::FileTransferBridge> bridge = FileTransfer(state);
  if (!bridge) {
    return Fail(state, NYCDESK_ERR_NO_INSTANCE, "文件通道未挂载（需要常驻会话）");
  }
  try {
    if (!bridge->RequestPause(id)) {
      // 会话内文件族没有暂停语义：如实回 UNSUPPORTED，界面据此隐藏按钮。
      return Fail(state, NYCDESK_ERR_UNSUPPORTED, "这条传输不支持暂停（会话内文件族）");
    }
  } catch (...) {
    return Fail(state, NYCDESK_ERR_INTERNAL, "暂停文件传输失败");
  }
  return NYCDESK_OK;
}

int32_t nycdesk_transfer_resume(NycdeskInstance* instance, uint32_t id) {
  if (instance == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  if (id == 0) {
    return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的继续参数");
  }
  const std::shared_ptr<nycdesk::session::FileTransferBridge> bridge = FileTransfer(state);
  if (!bridge) {
    return Fail(state, NYCDESK_ERR_NO_INSTANCE, "文件通道未挂载（需要常驻会话）");
  }
  try {
    if (!bridge->RequestResume(id)) {
      return Fail(state, NYCDESK_ERR_UNSUPPORTED, "这条传输不支持继续（会话内文件族）");
    }
  } catch (...) {
    return Fail(state, NYCDESK_ERR_INTERNAL, "继续文件传输失败");
  }
  return NYCDESK_OK;
}

int32_t nycdesk_transfer_snapshot(NycdeskInstance* instance, NycdeskTransferInfo* out) {
  if (instance == nullptr || out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kBaseSize =
      offsetof(NycdeskTransferInfo, transferred) + sizeof(std::uint64_t);
  if (reported < kBaseSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  std::lock_guard<std::mutex> lock(state->mutex);
  const NycdeskTransferInfo& info = state->transfer_snapshot;
  out->id = info.id;
  out->event = info.event;
  out->outcome = info.outcome;
  out->outgoing = info.outgoing;
  out->total = info.total;
  out->transferred = info.transferred;
  constexpr std::size_t kRateEnd =
      offsetof(NycdeskTransferInfo, rate_bps) + sizeof(std::uint64_t);
  if (reported >= kRateEnd) {
    out->rate_bps = info.rate_bps;
  }
  constexpr std::size_t kPausedEnd = offsetof(NycdeskTransferInfo, paused) + sizeof(std::int32_t);
  if (reported >= kPausedEnd) {
    out->paused = info.paused;
  }
  return NYCDESK_OK;
}

// ---------------------------------------------------------------------------
// v1.27 剪贴板入口（schema_rev 34）
// ---------------------------------------------------------------------------

int32_t nycdesk_clipboard_available(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  const std::shared_ptr<State> state = instance->state;
  if (!ClipboardBridgeOf(state)) {
    return 0;
  }
  return state->session_running.load() ? 1 : 0;
}

int32_t nycdesk_clipboard_status(NycdeskInstance* instance, NycdeskClipboardStatus* out) {
  if (instance == nullptr || out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kBaseSize =
      offsetof(NycdeskClipboardStatus, applied_seq) + sizeof(std::uint32_t);
  if (reported < kBaseSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  const std::shared_ptr<nycdesk::session::ClipboardBridge> bridge = ClipboardBridgeOf(state);
  out->local_available = 0;
  out->has_remote = 0;
  out->remote_seq = 0;
  out->remote_formats = 0;
  out->remote_sensitive = 0;
  out->pending_ready = 0;
  out->assembling_total = 0;
  out->assembling_received = 0;
  out->applied_seq = 0;
  if (bridge) {
    const nycdesk::session::ClipboardBridge::Snapshot snapshot = bridge->Get();
    out->local_available = snapshot.local_available ? 1 : 0;
    out->has_remote = snapshot.has_remote ? 1 : 0;
    out->remote_seq = snapshot.remote_seq;
    out->remote_formats = snapshot.remote_formats;
    out->remote_sensitive = snapshot.remote_sensitive ? 1 : 0;
    out->pending_ready = snapshot.pending_ready ? 1 : 0;
    out->assembling_total = snapshot.assembling_total;
    out->assembling_received = snapshot.assembling_received;
    out->applied_seq = snapshot.applied_seq;
    std::lock_guard<std::mutex> lock(state->mutex);
    state->clipboard_hint = snapshot.remote_hint;
    state->clipboard_detail = snapshot.detail;
  }
  return NYCDESK_OK;
}

int32_t nycdesk_clipboard_fetch(NycdeskInstance* instance, int32_t format) {
  if (instance == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  const std::shared_ptr<nycdesk::session::ClipboardBridge> bridge = ClipboardBridgeOf(state);
  if (!bridge) {
    return Fail(state, NYCDESK_ERR_NO_INSTANCE, "剪贴板未挂载（需要常驻会话）");
  }
  // format 是**位号**（0=Text 1=Png 2=Dib 3=Files），不是位掩码 —— 与协议枚举取值一致。
  if (format < 0 || format > 3) {
    return Fail(state, NYCDESK_ERR_INVALID_ARGUMENT, "无效的剪贴板格式");
  }
  const auto protocol_format = static_cast<nycdesk::protocol::ClipboardFormat>(format);
  if (!bridge->RequestFetch(protocol_format)) {
    return Fail(state, NYCDESK_ERR_NOT_FOUND, "对端还没有剪贴板内容");
  }
  return NYCDESK_OK;
}

int32_t nycdesk_clipboard_apply(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  const std::shared_ptr<nycdesk::session::ClipboardBridge> bridge = ClipboardBridgeOf(state);
  if (!bridge) {
    return Fail(state, NYCDESK_ERR_NO_INSTANCE, "剪贴板未挂载（需要常驻会话）");
  }
  if (!bridge->RequestApply()) {
    return Fail(state, NYCDESK_ERR_NOT_FOUND, "还没有拉到内容（先 fetch）");
  }
  return NYCDESK_OK;
}

int32_t nycdesk_clipboard_push(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::shared_ptr<State> state = instance->state;
  const std::shared_ptr<nycdesk::session::ClipboardBridge> bridge = ClipboardBridgeOf(state);
  if (!bridge) {
    return Fail(state, NYCDESK_ERR_NO_INSTANCE, "剪贴板未挂载（需要常驻会话）");
  }
  if (!bridge->RequestPush()) {
    return Fail(state, NYCDESK_ERR_UNSUPPORTED, "本端没有剪贴板后端");
  }
  return NYCDESK_OK;
}

const char* nycdesk_clipboard_hint(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  return TransferString(instance->state, instance->state->clipboard_hint);
}

const char* nycdesk_clipboard_detail(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  return TransferString(instance->state, instance->state->clipboard_detail);
}

const char* nycdesk_transfer_name(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  return TransferString(instance->state, instance->state->transfer_name);
}

const char* nycdesk_transfer_peer(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  return TransferString(instance->state, instance->state->transfer_peer);
}

const char* nycdesk_transfer_path(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  return TransferString(instance->state, instance->state->transfer_path);
}

const char* nycdesk_transfer_detail(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  return TransferString(instance->state, instance->state->transfer_detail);
}

// ---------------------------------------------------------------------------
// v1.24 文件管理写操作（schema_rev 31，NYCD-264）
// ---------------------------------------------------------------------------

int32_t nycdesk_file_available(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  return FileManagerBridgeOf(instance->state) != nullptr ? 1 : 0;
}

int32_t nycdesk_file_list(NycdeskInstance* instance, const char* path,
                          const char* page_token) {
  if (instance == nullptr || path == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const auto manager = FileManagerBridgeOf(instance->state);
  if (!manager) {
    return NYCDESK_ERR_NOT_FOUND;
  }
  return manager->RequestList(path, page_token == nullptr ? "" : page_token)
             ? NYCDESK_OK
             : NYCDESK_ERR_NOT_FOUND;
}

int32_t nycdesk_file_mkdir(NycdeskInstance* instance, const char* path, int32_t parents) {
  if (instance == nullptr || path == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const auto manager = FileManagerBridgeOf(instance->state);
  if (!manager) {
    return NYCDESK_ERR_NOT_FOUND;
  }
  return manager->RequestMkdir(path, parents != 0) ? NYCDESK_OK : NYCDESK_ERR_NOT_FOUND;
}

int32_t nycdesk_file_delete(NycdeskInstance* instance, const char* path, int32_t flags) {
  if (instance == nullptr || path == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const auto manager = FileManagerBridgeOf(instance->state);
  if (!manager) {
    return NYCDESK_ERR_NOT_FOUND;
  }
  const bool recursive = (flags & NYCDESK_FILE_DELETE_RECURSIVE) != 0;
  return manager->RequestDelete(path, recursive) ? NYCDESK_OK : NYCDESK_ERR_NOT_FOUND;
}

int32_t nycdesk_file_move(NycdeskInstance* instance, const char* from, const char* to) {
  if (instance == nullptr || from == nullptr || to == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const auto manager = FileManagerBridgeOf(instance->state);
  if (!manager) {
    return NYCDESK_ERR_NOT_FOUND;
  }
  return manager->RequestMove(from, to) ? NYCDESK_OK : NYCDESK_ERR_NOT_FOUND;
}

int32_t nycdesk_file_rename(NycdeskInstance* instance, const char* path, const char* name) {
  if (instance == nullptr || path == nullptr || name == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const auto manager = FileManagerBridgeOf(instance->state);
  if (!manager) {
    return NYCDESK_ERR_NOT_FOUND;
  }
  return manager->RequestRename(path, name) ? NYCDESK_OK : NYCDESK_ERR_NOT_FOUND;
}

int32_t nycdesk_file_stat(NycdeskInstance* instance, const char* const* paths,
                          uint32_t count) {
  if (instance == nullptr || (paths == nullptr && count != 0)) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const auto manager = FileManagerBridgeOf(instance->state);
  if (!manager) {
    return NYCDESK_ERR_NOT_FOUND;
  }
  std::vector<std::string> list;
  list.reserve(count);
  for (uint32_t index = 0; index < count; ++index) {
    if (paths[index] == nullptr) {
      return NYCDESK_ERR_INVALID_ARGUMENT;
    }
    list.emplace_back(paths[index]);
  }
  return manager->RequestStat(std::move(list)) ? NYCDESK_OK : NYCDESK_ERR_NOT_FOUND;
}

int32_t nycdesk_file_copy(NycdeskInstance* instance, const char* copy_id,
                          const char* const* sources, uint32_t count, const char* dest_dir,
                          int32_t recursive, int32_t conflict) {
  if (instance == nullptr || copy_id == nullptr || dest_dir == nullptr ||
      (sources == nullptr && count != 0)) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const auto manager = FileManagerBridgeOf(instance->state);
  if (!manager) {
    return NYCDESK_ERR_NOT_FOUND;
  }
  nycdesk::protocol::FileConflictPolicy policy = nycdesk::protocol::FileConflictPolicy::Fail;
  switch (conflict) {
    case NYCDESK_FILE_CONFLICT_OVERWRITE:
      policy = nycdesk::protocol::FileConflictPolicy::Overwrite;
      break;
    case NYCDESK_FILE_CONFLICT_SKIP:
      policy = nycdesk::protocol::FileConflictPolicy::Skip;
      break;
    case NYCDESK_FILE_CONFLICT_RENAME:
      policy = nycdesk::protocol::FileConflictPolicy::Rename;
      break;
    default:
      policy = nycdesk::protocol::FileConflictPolicy::Fail;
      break;
  }
  std::vector<std::string> list;
  list.reserve(count);
  for (uint32_t index = 0; index < count; ++index) {
    if (sources[index] == nullptr) {
      return NYCDESK_ERR_INVALID_ARGUMENT;
    }
    list.emplace_back(sources[index]);
  }
  return manager->RequestCopy(copy_id, std::move(list), dest_dir, recursive != 0, policy)
             ? NYCDESK_OK
             : NYCDESK_ERR_NOT_FOUND;
}

int32_t nycdesk_file_op_kind(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return -1;
  }
  std::lock_guard<std::mutex> lock(instance->state->mutex);
  return instance->state->file_op_kind;
}

const char* nycdesk_file_op_json(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return "";
  }
  return TransferString(instance->state, instance->state->file_op_json);
}

// ---------------------------------------------------------------------------
// v1.37 桌面端录像入口（NYCD-499）
// ---------------------------------------------------------------------------
//
// 这一组只做搬运：起停直接调录制器（状态机线程安全，写盘在录制器自己的写线程），
// 快照/message/path 从录制器读 —— 与 camera 同一条纪律：本层不自己推断状态。

int32_t nycdesk_record_available(NycdeskInstance* instance) {
  if (instance == nullptr) {
    return 0;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::lock_guard<std::mutex> lock(state->mutex);
    return (state->recording_control != nullptr && state->session_running.load()) ? 1 : 0;
  } catch (...) {
    return 0;
  }
}

int32_t nycdesk_record_start(NycdeskInstance* instance, int32_t kind, const char* directory) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (kind != NYCDESK_RECORD_KIND_SCREEN && kind != NYCDESK_RECORD_KIND_CAMERA) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  if (directory == nullptr || directory[0] == '\0') {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    std::shared_ptr<nycdesk::media::H264Recorder> recorder;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (state->recording_control == nullptr || !state->session_running.load()) {
        state->last_error_code = NYCDESK_ERR_UNSUPPORTED;
        state->last_error = "本会话没有录像通道（需要常驻会话在运行）";
        return NYCDESK_ERR_UNSUPPORTED;
      }
      recorder = state->recording_control->recorder(kind);
    }
    if (recorder == nullptr) {
      return NYCDESK_ERR_UNSUPPORTED;
    }
    const std::uint64_t epoch_ms = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    // now_ms 必须与 RunVideoClient 的 NowMs(clock) 同源（MonotonicUs()/1000 = SteadyClock 口径），
    // 否则关键帧重试/超时判据会拿两个不同原点的毫秒相减。
    const nycdesk::Status status =
        recorder->Start(std::string(directory), epoch_ms, nycdesk::MonotonicUs() / 1000u);
    if (IsOk(status)) {
      return NYCDESK_OK;
    }
    if (status == nycdesk::Status::InvalidArgument) {
      return NYCDESK_ERR_INVALID_ARGUMENT;
    }
    if (status == nycdesk::Status::Busy) {
      return NYCDESK_ERR_BUSY;
    }
    if (status == nycdesk::Status::AlreadyExists) {
      return NYCDESK_ERR_ALREADY_EXISTS;
    }
    return NYCDESK_ERR_IO;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_record_stop(NycdeskInstance* instance, int32_t kind) {
  if (instance == nullptr) {
    return NYCDESK_ERR_NO_INSTANCE;
  }
  if (kind != NYCDESK_RECORD_KIND_SCREEN && kind != NYCDESK_RECORD_KIND_CAMERA) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    const std::shared_ptr<nycdesk::media::H264Recorder> recorder =
        RecordingRecorderOf(state, kind);
    if (recorder == nullptr) {
      return NYCDESK_ERR_UNSUPPORTED;
    }
    (void)recorder->Stop(nycdesk::MonotonicUs());
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

int32_t nycdesk_record_status(NycdeskInstance* instance, int32_t kind,
                              NycdeskRecordingStatus* out) {
  if (instance == nullptr || out == nullptr) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  if (kind != NYCDESK_RECORD_KIND_SCREEN && kind != NYCDESK_RECORD_KIND_CAMERA) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  const std::size_t reported = out->struct_size;
  constexpr std::size_t kMinimumSize =
      offsetof(NycdeskRecordingStatus, state) + sizeof(std::int32_t);
  if (reported < kMinimumSize) {
    return NYCDESK_ERR_INVALID_ARGUMENT;
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    nycdesk::media::RecordingSnapshot snapshot{};
    const std::shared_ptr<nycdesk::media::H264Recorder> recorder =
        RecordingRecorderOf(state, kind);
    if (recorder != nullptr) {
      snapshot = recorder->Snapshot();
    }
    out->state = static_cast<int32_t>(snapshot.state);
    if (reported >= offsetof(NycdeskRecordingStatus, frames) + sizeof(std::uint64_t)) {
      out->frames = snapshot.frames;
    }
    if (reported >= offsetof(NycdeskRecordingStatus, bytes) + sizeof(std::uint64_t)) {
      out->bytes = snapshot.bytes;
    }
    if (reported >= offsetof(NycdeskRecordingStatus, duration_ms) + sizeof(std::uint64_t)) {
      out->duration_ms = snapshot.duration_ms;
    }
    return NYCDESK_OK;
  } catch (...) {
    return NYCDESK_ERR_INTERNAL;
  }
}

const char* nycdesk_record_message(NycdeskInstance* instance, int32_t kind) {
  if (instance == nullptr) {
    return "";
  }
  if (kind != NYCDESK_RECORD_KIND_SCREEN && kind != NYCDESK_RECORD_KIND_CAMERA) {
    return "";
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    const std::shared_ptr<nycdesk::media::H264Recorder> recorder =
        RecordingRecorderOf(state, kind);
    thread_local std::string buffer;
    buffer = recorder != nullptr ? recorder->message() : std::string();
    return buffer.c_str();
  } catch (...) {
    return "";
  }
}

const char* nycdesk_record_path(NycdeskInstance* instance, int32_t kind) {
  if (instance == nullptr) {
    return "";
  }
  if (kind != NYCDESK_RECORD_KIND_SCREEN && kind != NYCDESK_RECORD_KIND_CAMERA) {
    return "";
  }
  try {
    const std::shared_ptr<State> state = instance->state;
    const std::shared_ptr<nycdesk::media::H264Recorder> recorder =
        RecordingRecorderOf(state, kind);
    thread_local std::string buffer;
    buffer = recorder != nullptr ? recorder->path() : std::string();
    return buffer.c_str();
  } catch (...) {
    return "";
  }
}

}  // extern "C"
