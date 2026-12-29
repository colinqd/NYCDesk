// 双向对等会话：把「一条通道 + 两套方向」收成一个可测试的状态机。
//
// 边界：
//   * 传输（重连/心跳/定时）在 transport::Channel，本类只调 Tick/PollMessage；
//   * 组帧在 media::VideoReceiver，本类只按 MediaHeader.stream_id 分流；
//   * 业务（捕获/编码/解码/注入）通过回调交给 runner。
//   * 关键帧请求（id=7）与错误回报（id=10）**在本层产出**：组帧器只知道「要重同步」，
//     把它变成协议消息、以及把「角色冲突 / 能力不足」变成错误码，都是会话层的事实。
//     信令服务只转发不重建一份（否则两边的判据会漂移）。
//
// 兼容模式：既有 host/client runner 与 smoke 脚本不发 hello/start。
// 因此 config.auto_active=true 时构造即 Active，入站 Input 直接交给回调。
// 版学校验仍然生效：一旦收到 hello，低版本一律 VERSION_UNSUPPORTED 并关闭通道（修 F-05）。

#ifndef NYCDESK_SESSION_PEER_SESSION_HPP_
#define NYCDESK_SESSION_PEER_SESSION_HPP_

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/errors_gen.hpp"
#include "nycdesk/media/video_wire.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/send_queue.hpp"

namespace nycdesk {

namespace json {
class Value;
}  // namespace json

namespace session {

// 媒体流向（生产者 → 消费者）。stream_id 1/0/3 归 host_to_client，2 归 client_to_host。
inline constexpr const char* kDirectionHostToClient = "host_to_client";
// 媒体流 3（被控端麦克风 → 主控端）单列一个方向，**不并进 host_to_client**：
// 那一路的帧号是 AAC 帧序（约 47/s），与视频的帧序毫无关系，混进同一个组帧器会让
// 「序号跳空 = 丢包」的判定对两路都失真（视频会被算成丢了几十帧，音频自己被算成连续丢包）。
// 代价是收包方必须显式排空这一路 —— 不排空的表现是「界面说正在播放，一帧也没到」，
// 所以 client_runner 的每一拍都要先问这一路（tests/native/peer_session_test.cpp 钉住）。
inline constexpr const char* kDirectionHostAudio = "stream_3";
inline constexpr const char* kDirectionClientToHost = "client_to_host";

// host→client 的媒体流号（schema_rev 24 起三路）：0 桌面、1 摄像头、3 麦克风。
// 2 被 client→host 占用（见上面的注释），所以音频不能取 2 —— 同一条 TCP 上两个方向
// 共用 stream_id 空间，撞号会让客户端把对端发来的音频当成自己这一侧的流。
inline constexpr std::uint8_t kDesktopStreamId = 0;
inline constexpr std::uint8_t kCameraStreamId = 1;
inline constexpr std::uint8_t kAudioStreamId = 3;

// 解码失败日志的限速窗口（R-06）。
//
// 为什么必须限速：坏版本的对端会按帧率重推**同一条**坏消息（正是 #79 的形态），
// 不限速时每秒几十行 printf 会把「留一条证据」变成第二个故障（管道/磁盘 IO 堵住会话循环）。
// 窗口内被压掉的条数单独累计，并在下一个窗口打一行 `session.drop_suppressed`：
// 只打 5 条而不说压了多少，在日志里与"只坏了 5 条"长得一模一样。
inline constexpr std::uint64_t kDecodeDropLogWindowMs = 1000;
inline constexpr std::uint64_t kDecodeDropLogBurst = 5;

enum class SessionPhase : std::uint8_t {
  Idle = 0,
  Negotiating = 1,
  Active = 2,
  Closed = 3,
};

enum class ReleaseCause : std::uint8_t {
  Bye = 0,
  ChannelClosed = 1,
  SilentTimeout = 2,
  LocalClose = 3,
  // 对端发来**致命**的 session.error（fatal=true，或落在身份/认证白名单里的码）。
  // 与 Bye 分开记：两者都结束会话，但一个是「对端正常收工」，一个是「对端说这条会话
  // 不能再继续」—— 日志与自测要能区分，否则「会话为什么断了」只能靠猜。
  PeerError = 4,
};

const char* ReleaseCauseName(ReleaseCause cause) noexcept;

struct ReleaseEvent {
  std::string direction;
  ReleaseCause cause{ReleaseCause::Bye};
  std::uint64_t at_ms{0};
};

struct PeerSessionConfig {
  protocol::Role local_role{protocol::Role::Host};
  bool auto_active{false};
  // 方向静默判活（防半开 socket）：某方向曾有过入站活动、此后这么久没有一个字节，就为该方向
  // 发一次 ReleaseEvent{SilentTimeout}。
  // ★ 这个事件**不是**会话结束，也不许拿来放注入键（2026-12-03 审查 1.1）：用户按住左键拖
  //   窗口、手停 3 秒不动是正常操作，而"链路还活着"与"键还按着"是两件互不相干的事实。
  //   宿主曾把它接到 ReleaseAll 上，用户在拖拽中途掉了手。要"失联就放键"得另立判据。
  std::uint32_t silent_release_ms{3000};
  // 认不出的会话消息最多多久回一条 VERSION_UNSUPPORTED（同一个会话内）。
  //
  // 为什么要限：schema_rev 12 定的是「认不出来就明确回错」，考虑的是低频控制消息（锁屏
  // 按钮）。但高频通道（光标 40–80 B、最高 60 Hz）走的是同一个兜底分支 —— 新端给老端发光标，
  // 老端每秒回 60 条 session.error，新端每条都记一行 stderr + 一个 log::Event：带宽、日志、
  // CPU 三处同时被打，而 fatal=false 让会话看起来还活着，现场会被归因成「协议坏了」。
  //
  // 语义：**第一条一定回**（排障时必须有反馈），此后同一个会话里每满这个间隔最多再回一条；
  // 被压下去的只累计、不静默丢（见 unsupported_replies_suppressed()）。0 = 每条都回（等价于不限速）。
  //
  // 为什么是"每个会话一个窗口"而不是"每种消息一个窗口"：这些未知消息说的是同一件事
  // ——"你的版本比我旧"。给每种消息各开一个预算，等于给攻击面乘以消息种类数。
  std::uint32_t unsupported_reply_interval_ms{1000};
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
  // 收到对端 VIDEO_FEEDBACK（schema_rev 18）时回调：被控端据此做拥塞自适应。
  // 为什么是回调而不是在会话层直接调控制器：这一层不认识编码器，也不该替编码器决定
  // 「降多少」——它只负责把测量交出去（与 InputStatsHandler 同一条纪律）。
  using VideoFeedbackHandler = std::function<void(const protocol::VideoFeedback&)>;
  // 收到对端 STATS（schema_rev 18 起被控端每秒发一次，带自适应目标）时回调。
  using StatsHandler = std::function<void(const protocol::Stats&)>;
  using ReleaseHandler = std::function<void(const ReleaseEvent&)>;
  // 收到对端 session.error（id=10）时回调。**非致命**错误（fatal=false 且不在
  // 身份/认证白名单里）只记账 + 上报，会话继续：一条 session.config 不被支持不该
  // 杀掉整条会话（NYCD-87）。致命错误也会回调一次，然后按 PeerError 结束会话 ——
  // 上报与「结束」是两件事，调用方需要知道发生了什么才轮得到它做决定。
  using ErrorHandler = std::function<void(const protocol::Error&)>;

  // 文件互传（schema_rev 21）。六条消息各自一个回调，理由与 lock/privacy ack 相同：
  // 它们进入的是同一个接收端状态机的不同转移（开始 / 信用 / 数据 / 结束 / 中止），
  // 合成一个"万能文件事件"会让接收端再用字段猜一遍类型。
  // 回调运行在会话线程，不得阻塞（落盘本身在回调里完成，64 KB 一次的写入是可接受的）。
  using FileOfferHandler = std::function<void(const protocol::FileOffer&)>;
  using FileAcceptHandler = std::function<void(const protocol::FileAccept&)>;
  using FileRejectHandler = std::function<void(const protocol::FileReject&)>;
  using FileChunkHandler = std::function<void(const protocol::FileChunk&)>;
  using FileDoneHandler = std::function<void(const protocol::FileDone&)>;
  using FileCancelHandler = std::function<void(const protocol::FileCancel&)>;

  // 文件管理器（schema_rev 30，NYCD-234）：file_list / file_get。
  //
  // 为什么处理器**直接填好应答**而不是返回 Status：这两条消息的失败原因就是用户的下一步
  // 动作（NOT_FOUND 换路径 / ACCESS_DENIED 别再试 / IS_DIRECTORY 点进去 / BUSY 等一会），
  // 让会话层从 Status 反推等于把业务语义复制一份 —— 与 lock_screen / camera_start 同一条
  // 纪律。file_list 的应答恒发（请求方在等它）；file_get 只在 error_code 非空时才发
  // （成功时那条 file_offer 就是应答，多回一条空包只是噪声）。
  using FileListHandler =
      std::function<void(const protocol::FileList& request, protocol::FileList* response)>;
  using FileGetHandler =
      std::function<void(const protocol::FileGet& request, protocol::FileGet* response)>;
  // 应答侧的只读回调：主控端靠它拿到目录内容与失败原因。分两个而不是复用上面的 handler ——
  // 请求处理器要**填**应答（它有副作用），应答处理器只消费（它没有）。
  using FileListResponseHandler = std::function<void(const protocol::FileList&)>;
  using FileGetResponseHandler = std::function<void(const protocol::FileGet&)>;

  // 文件管理器的写操作（schema_rev 31，NYCD-264）。与浏览族同一条纪律：处理器**填好
  // 应答**再返回，错误码由业务层给（会话层不认识 OS）。file_copy_start 的受理应答同样
  // 由处理器填；受理后进度/结束两事件由宿主自己的循环推。
  using FileMkdirHandler =
      std::function<void(const protocol::FileMkdir& request, protocol::FileMkdir* response)>;
  using FileDeleteHandler =
      std::function<void(const protocol::FileDelete& request, protocol::FileDelete* response)>;
  using FileMoveHandler =
      std::function<void(const protocol::FileMove& request, protocol::FileMove* response)>;
  using FileRenameHandler =
      std::function<void(const protocol::FileRename& request, protocol::FileRename* response)>;
  using FileStatHandler =
      std::function<void(const protocol::FileStat& request, protocol::FileStat* response)>;
  using FileCopyStartHandler = std::function<void(const protocol::FileCopyStart& request,
                                                  protocol::FileCopyStart* response)>;
  // 主控端的应答回调（请求 → 应答两个方向必须分开：宿主若把应答也交给请求处理器，
  // 一次「建目录的结果」会被当成第二次建目录去执行）。
  using FileMkdirResponseHandler = std::function<void(const protocol::FileMkdir&)>;
  using FileDeleteResponseHandler = std::function<void(const protocol::FileDelete&)>;
  using FileMoveResponseHandler = std::function<void(const protocol::FileMove&)>;
  using FileRenameResponseHandler = std::function<void(const protocol::FileRename&)>;
  using FileStatResponseHandler = std::function<void(const protocol::FileStat&)>;
  using FileCopyStartResponseHandler = std::function<void(const protocol::FileCopyStart&)>;
  // 主控端的只读回调：复制进度与结束（被控端不发这两条，收到说明方向不对）。
  using FileCopyProgressHandler = std::function<void(const protocol::FileCopyProgress&)>;
  using FileCopyDoneHandler = std::function<void(const protocol::FileCopyDone&)>;
  // 独立文件通道的公告（schema_rev 33）：被控端在会话认证之后下发端口与一次性令牌。
  // 主控端收到它就去连**另一条**连接；收不到（老被控端）就继续用会话内的文件族。
  using FileChannelHandler = std::function<void(const protocol::FileChannel&)>;

  // 剪贴板（schema_rev 34，NYCD-328 阶段二）。三条消息两个方向，处理器按"谁在做什么"分：
  //   * ClipboardHandler：收到对端的通知（只带格式，不带内容）；
  //   * ClipboardGetHandler：收到对端的拉取请求（本端要读剪贴板并**发**一串应答）；
  //   * ClipboardDataHandler：收到对端发来的内容块（可能多条，拼装由业务层做）。
  // 不合并成一个 handler：三条消息的副作用完全不同（记一条状态 / 读本机剪贴板 /
  // 累积字节），合并之后每个调用点都要先判一次方向。
  using ClipboardHandler = std::function<void(const protocol::Clipboard&)>;
  using ClipboardGetHandler = std::function<void(const protocol::ClipboardGet&)>;
  using ClipboardDataHandler = std::function<void(const protocol::ClipboardData&)>;

  // keyframe_request（session.keyframe_request，id=7）。
  //
  // 这条消息有两个方向，各自有独立的处理器，因为它们是两件不同的事：
  //   * KeyframeRequestHandler：**收到**对端请求 → 被控端据此强制编码器出 IDR；
  //   * KeyframeSentHandler：本端**发出**请求 → 日志/自测要能看见「谁在哪一帧请求了」。
  // 合成一个 handler 会让日志分不清方向，而排障时这正是最贵的那一个问题。
  using KeyframeRequestHandler = std::function<Status(const protocol::KeyframeRequest&)>;
  using KeyframeSentHandler = std::function<void(const protocol::KeyframeRequest&)>;

  // 会话控制（schema_rev 12）：lock_screen(15) / privacy_screen(17)。
  //
  // 处理器直接**填好 ack 再返回**，而不是返回一个 Status 让会话层翻译：成功、失败、
  // 降级三种结果的字段集不同（lock_error 只对锁屏失败有意义，capture_excluded 只对
  // 隐私屏有意义），让翻译层去认这三件事就等于把平台语义搬回 common。
  using LockScreenHandler =
      std::function<void(const protocol::LockScreen& request, protocol::LockScreenAck* ack)>;
  using PrivacyScreenHandler =
      std::function<void(const protocol::PrivacyScreen& request, protocol::PrivacyScreenAck* ack)>;
  // 主控端收到 privacy_screen_ack 时回调（v1.32 桌面主控端入口）。与 host_audio_state
  // 同一条纪律：ack 是唯一真相，界面不做乐观置位；降级（capture_excluded=false）与
  // 失败必须能分开，所以这里交的是完整 ack 而不是一个 bool。
  using PrivacyScreenAckHandler = std::function<void(const protocol::PrivacyScreenAck&)>;
  // 主控端收到 lock_screen_ack / lock_state / lock_share_state 时回调（v1.33 桌面主控端
  // 入口）。与 privacy_screen_ack 同一条纪律：ack 是唯一真相，界面不做乐观置位；
  // lock_state 的 seq 只在宿主实例内单调（宿主重启归零），由消费者按「不重复」去重。
  using LockScreenAckHandler = std::function<void(const protocol::LockScreenAck&)>;
  using LockStateHandler = std::function<void(const protocol::LockState&)>;
  using LockShareStateHandler = std::function<void(const protocol::LockShareState&)>;

  // 远程解锁（schema_rev 14）。与 lock_screen 同一形态：处理器直接填好 ack 再返回。
  // 为什么 unlock 不返回 Status：它的四种失败（口令被拒/非锁屏态/执行端不可用/被用户关闭）
  // 是**业务结论**，不是错误传播；让会话层去翻译就得在 common 里再判一遍平台语义。
  using UnlockHandler =
      std::function<void(const protocol::Unlock& request, protocol::UnlockAck* ack)>;
  // 开关族。get 与 set 共用同一个处理器：两者的结果都是「现在的真值」，
  // 分成两个 handler 会让「set 之后立刻 get 到旧值」这类竞态多一处可写代码的地方。
  using UnlockServiceHandler =
      std::function<void(bool set, bool enabled, protocol::UnlockServiceState* state)>;
  // 主控端收到 unlock_service_state 时回调（v1.35 桌面主控端入口）。get 与 set 共用
  // 这一条回包：running / available 是宿主实查 SCM 的真值，界面不做乐观置位。
  using UnlockServiceStateHandler = std::function<void(const protocol::UnlockServiceState&)>;
  // 主控端收到 unlock_ack 时回调（v1.36 桌面主控端入口）。ack 是解锁的唯一真相。
  using UnlockAckHandler = std::function<void(const protocol::UnlockAck&)>;

  // CONFIG（session.config，id=5）能力判定：返回 NotSupported 表示本端不具备请求的
  // 编码能力组合，会话层据此回 CAPABILITY_UNSUPPORTED。
  //
  // 为什么判据由 runner 注入：能力真值来自平台层（MediaEngine::QueryCaps），而会话层
  // 在 common，不认识编码器也不该认识；判据本身（ValidateConfigAgainstCaps）也在 common，
  // 所以这里只留一个「问一句能不能」的钩子。
  using ConfigHandler = std::function<Status(const protocol::Config&)>;

  // 摄像头族（schema_rev 21）。
  //
  // 为什么 start/stop 的处理器**直接填一条 camera_state**而不是返回 Status：
  //   「拒绝 / 无设备 / 被占用 / 隐私开关禁用」这四种结果对客户端的下一步动作完全不同，
  //   而它们只能靠 CameraState 的 state + error_code 表达。让会话层从 Status 反推这几条
  //   等于把业务语义搬到会话层再写一份 —— 而这份副本一定会在下一版与真实原因漂移。
  //   list/state 两个方向的处理器是只读消费（客户端 UI 更新），回调即可。
  using CameraListHandler = std::function<void(const protocol::CameraList&)>;
  using CameraStateHandler = std::function<void(const protocol::CameraState&)>;
  using CameraStartHandler =
      std::function<void(const protocol::CameraStart&, protocol::CameraState* response)>;
  using CameraStopHandler =
      std::function<void(const protocol::CameraStop&, protocol::CameraState* response)>;

  // 麦克风族（schema_rev 24，NYCD-154）。与摄像头族**逐条同构**，理由也一样：
  //   * start/stop 的处理器直接填一条 audio_state —— 「拒绝 / 无设备 / 被占用 / 隐私开关」
  //     这四种结果对客户端的下一步动作完全不同，让会话层从 Status 反推就是把业务语义
  //     复制一份，而副本一定会在下一版与真实原因漂移；
  //   * list/state 是只读推送（客户端 UI 更新），回调即可。
  // 为什么单独一族而不是复用 camera_*：两条流的同意开关不同（--allow-audio /
  // --allow-camera），主控端也要求能只开麦克风不开摄像头。合成一族就把两个同意绑死了。
  using AudioListHandler = std::function<void(const protocol::AudioList&)>;
  using AudioStateHandler = std::function<void(const protocol::AudioState&)>;
  using AudioStartHandler =
      std::function<void(const protocol::AudioStart&, protocol::AudioState* response)>;
  using AudioStopHandler =
      std::function<void(const protocol::AudioStop&, protocol::AudioState* response)>;

  // 被控端外放静音（schema_rev 29，COL-255）。host_audio 是**有应答的请求**，与 lock_screen
  // 同一条形态：处理器直接填好 state 再返回（成功 / 不支持 / 失败三种结论的字段集不同，
  // 让会话层去翻译等于把平台语义搬回 common）。
  // host_audio_state 在两个方向上都会被看到：被控端自己发的回包（宿主侧日志已在这里打）
  // 与主控端收到的推送（UI 据此改按钮）。回调只交出去，不改任何字段。
  using HostAudioHandler =
      std::function<void(const protocol::HostAudio& request, protocol::HostAudioState* state)>;
  using HostAudioStateHandler = std::function<void(const protocol::HostAudioState&)>;

  // 画面开关（schema_rev 36，NYCD-433 任务 B）：见 SetVideoEnableHandler。
  using VideoEnableHandler = std::function<void(const protocol::VideoEnable& request)>;

  // 可视区（schema_rev 22）：主控端上报「在看哪一块」，被控端回报「实际裁了哪一块」。
  //
  // 为什么是两个独立回调而不是一个双向 handler：两条消息的消费者完全不同 —— 被控端拿
  // viewport 去重配编码几何（会话层不认识编码器，所以只交出去），主控端拿 ack 决定
  // 「零缩放直出」还是「照旧缩放显示」（会话层不认识 Surface）。合成一个会让两个 runner
  // 各写一遍"这条到底是请求还是应答"的字段猜测。
  using ViewportHandler = std::function<void(const protocol::Viewport&)>;
  using ViewportAckHandler = std::function<void(const protocol::ViewportAck&)>;

  // 光标通道（schema_rev 26，NYCD-201）。三个处理器而不是一个"光标事件"：
  //   * CursorHandler        —— 高频位置（被控端 → 主控端），接收端按 seq 丢旧值；
  //   * CursorShapeHandler   —— 低频位图，接收端按 shape_id 进 LRU；
  //   * CursorShapeRequestHandler —— 客户端要某个形状，被控端据此重发。
  // 合成一个是把"收到一张 4 KB 位图"和"收到一条 60 B 位置"塞进同一个状态机，而它们的
  // 处置（缓存一次 / 覆盖一次）本来就不同。
  using CursorHandler = std::function<void(const protocol::Cursor&)>;
  using CursorShapeHandler = std::function<void(const protocol::CursorShape&)>;
  using CursorShapeRequestHandler = std::function<void(const protocol::CursorShapeRequest&)>;
  // 运行期回退（schema_rev 27，COL-228）：被控端说"我又把指针烘回视频了"。主控端据此
  // 收起本地合成光标 —— 两个方向共用一个处理器，因为客户端只需要知道"现在画不画"。
  using CursorFallbackHandler = std::function<void(const protocol::CursorFallback&)>;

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
  // 处理一条非媒体入站报文（公开给单测：可以直接喂一条 unlock 并检查 wire 缓冲被清零）。
  void HandlePacket(std::vector<std::uint8_t>& packet, std::uint64_t now_ms);

  Status SendInput(const protocol::Input& input);
  Status SendBye(const protocol::Bye& bye);
  // 发一条 session.start（id=4）。被控端用它把自己的屏表回报给主控端（schema_rev 10）：
  // 屏表原先只在 signaling.register 上，直连的主控端（桌面壳）结构上拿不到；会话通道
  // 是唯一每条客户端路径都会经过的那条通道。
  Status SendStart(const protocol::Start& start);

  // 主动请求对端立刻出关键帧（这就是那唯一一处把「要 IDR」变成线上消息的地方，
  // 组帧器的请求与用户主动刷新都走它）。
  Status SendKeyframeRequest(protocol::KeyframeReason reason, std::uint32_t frame_id,
                             std::uint8_t stream_id = 0);

  // 发一条 session.video_feedback（id=25，schema_rev 18）：接收端每秒一次，告诉被控端
  // 「我实际收到多少」。被控端没收到过它就保持固定码率 —— 这就是老客户端兼容的落地点。
  Status SendVideoFeedback(const protocol::VideoFeedback& feedback);
  // 发一条 session.stats（id=8）。被控端用它把自己的自适应目标回报给主控端。
  Status SendStats(const protocol::Stats& stats);
  // 摄像头族（schema_rev 21）。
  Status SendCameraList(const protocol::CameraList& list);
  Status SendCameraStart(const protocol::CameraStart& start);
  Status SendCameraStop(const protocol::CameraStop& stop);
  Status SendCameraState(const protocol::CameraState& state);
  // 麦克风族（schema_rev 24）。
  Status SendAudioList(const protocol::AudioList& list);
  Status SendAudioStart(const protocol::AudioStart& start);
  Status SendAudioStop(const protocol::AudioStop& stop);
  Status SendAudioState(const protocol::AudioState& state);
  // 外放静音族（schema_rev 29）。
  Status SendHostAudio(const protocol::HostAudio& request);
  Status SendHostAudioState(const protocol::HostAudioState& state);
  // 画面开关（schema_rev 36，NYCD-433 任务 B）。
  Status SendVideoEnable(const protocol::VideoEnable& request);
  // 隐私屏请求（schema_rev 12）：主控端 → 被控端，被控端回 privacy_screen_ack。
  Status SendPrivacyScreen(const protocol::PrivacyScreen& request);
  // 锁屏请求（schema_rev 12）：主控端 → 被控端，被控端回 lock_screen_ack。
  Status SendLockScreen(const protocol::LockScreen& request);
  // 远程解锁请求（schema_rev 14）：主控端 → 被控端，被控端回 unlock_ack。
  // 口令不进发送队列：直发通道并擦除 wire body（见实现）。
  Status SendUnlock(const protocol::Unlock& request);
  // 解锁服务查询/启停（schema_rev 14）：主控端 → 被控端，被控端回 unlock_service_state。
  Status SendUnlockServiceGet(const protocol::UnlockServiceGet& request);
  Status SendUnlockServiceSet(const protocol::UnlockServiceSet& request);

  // 回一条控制应答（schema_rev 12）。为什么单独两个方法而不是 AcceptMessage：
  // 两条 ack 的结构不同，合成一个「万能 ack」就得在会话层做字段裁剪，而裁剪规则
  // 一旦与会话无关的调用点各写一份，线上就会出现「ack 缺 capature_excluded」这类事。
  Status SendLockScreenAck(const protocol::LockScreenAck& ack);
  Status SendPrivacyScreenAck(const protocol::PrivacyScreenAck& ack);
  Status SendUnlockAck(const protocol::UnlockAck& ack);
  Status SendUnlockServiceState(const protocol::UnlockServiceState& state);
  // 会话锁状态推送（schema_rev 13）：单向，不期望回执。
  Status SendLockState(const protocol::LockState& state);
  // 锁屏画面共享的状态推送（schema_rev 32）：单向，不期望回执。
  Status SendLockShareState(const protocol::LockShareState& state);

  // 文件管理器（schema_rev 30）的两个发送入口。与文件块分开：这两条是**控制**消息，
  // 走 Reliable 类（丢一条的结果是界面一直转圈），而 chunk/done 走 File 类（可让路）。
  Status SendFileList(const protocol::FileList& list);
  // 独立文件通道的公告（schema_rev 33）。走 Reliable：它是一条**控制**消息，
  // 丢了的表现是"主控端永远不知道有独立通道"，而它不会自己重发。
  Status SendFileChannel(const protocol::FileChannel& announce);
  // 剪贴板（schema_rev 34）：三条消息都是双向的，所以三个 Send 都放在这里。
  // clipboard_data 会被调多次（大图按 64 KiB 分块），调用方按块循环即可。
  Status SendClipboard(const protocol::Clipboard& notice);
  Status SendClipboardGet(const protocol::ClipboardGet& request);
  Status SendClipboardData(const protocol::ClipboardData& data);
  Status SendFileGet(const protocol::FileGet& reply);
  // 写操作（schema_rev 31）的发送入口。请求与应答共用同一条消息，走 Reliable 类。
  Status SendFileMkdir(const protocol::FileMkdir& message);
  Status SendFileDelete(const protocol::FileDelete& message);
  Status SendFileMove(const protocol::FileMove& message);
  Status SendFileRename(const protocol::FileRename& message);
  Status SendFileStat(const protocol::FileStat& message);
  Status SendFileCopyStart(const protocol::FileCopyStart& message);
  // 进度/结束只由被控端发；节流与顺序由 file_manager 保证，本层只编码入队。
  Status SendFileCopyProgress(const protocol::FileCopyProgress& progress);
  Status SendFileCopyDone(const protocol::FileCopyDone& done);

  // 光标通道（schema_rev 26）：三条消息各一个发送入口。与 input 同一条 Reliable 道 ——
  // 它们都是"晚 100 ms 用户就看得出"的消息，而单槽只保留最新的语义在发送侧
  // （session::CursorChannelSender），不在这一层。这一层只负责"编码 + 入队 + 计数"。
  Status SendCursor(const protocol::Cursor& cursor);
  Status SendCursorShape(const protocol::CursorShape& shape);
  Status SendCursorShapeRequest(const protocol::CursorShapeRequest& request);
  Status SendCursorFallback(const protocol::CursorFallback& fallback);

  // 发一条 session.viewport（id=32，schema_rev 22）：主控端在**手势结束**时上报可视区。
  // 会话层不节流、不去重 —— 那是主控端的策略（拖动中不发、300ms 防抖），放进这里会
  // 让"谁决定发多勤"变成两处各写一份。
  Status SendViewport(const protocol::Viewport& viewport);
  // 发一条 session.viewport_ack（id=33）：被控端回报实际采用的裁剪窗口。
  Status SendViewportAck(const protocol::ViewportAck& ack);

  // 把本会话的**所有**控制消息改成经分级发送队列（Reliable 类）。文件块/视频由调用方
  // 直接走同一个队列（File / Video 类），于是"输入插到文件前面"只需要一处优先级定义。
  // 传 nullptr = 回到直发 Channel（默认，老行为）。
  void SetSendQueue(transport::SendQueue* queue) { send_queue_ = queue; }

  // 发一条 session.error（id=10）。code 用生成物枚举，wire 名由 ErrorCodeName 给出。
  // 为什么这里只做「发出去」：错误码的**语义**判定分散在各自的业务分支里
  // （START 冲突、能力不足），集中到一处判断等于再造一张语义表。
  Status SendError(protocol::ErrorCode code, std::string_view message, bool fatal = false);

  bool TakeFrame(const std::string& direction, std::vector<std::uint8_t>* assembled,
                 protocol::MediaHeader* header);
  // 全量（两路流之和）与单路（0 桌面 / 1 摄像头）各一个入口：码率反馈与诊断行要用
  // 单路口径，否则摄像头流量会被当成桌面的实收带宽。
  //
  // 返回值是**副本**（optional）：全量现在是 VideoReceiver 求和出来的视图，没有可以指过去
  // 的存储；而把引用指进 receiver 再让它继续收包，本来就是把「读的那一刻」和「读到的数」
  // 拆成两件事。方向不存在时返回 nullopt。
  std::optional<media::VideoRecvStats> MediaStats(const std::string& direction) const;
  std::optional<media::VideoRecvStats> MediaStats(const std::string& direction,
                                                  std::uint8_t stream_id) const;

  SessionPhase phase() const noexcept { return phase_; }
  const std::string& last_error_code() const noexcept { return last_error_code_; }
  bool peer_bye() const noexcept { return peer_bye_; }
  std::uint64_t input_applied() const noexcept { return input_applied_; }
  std::uint64_t dropped_messages() const noexcept { return dropped_messages_; }
  // 文件管理器（schema_rev 30）收到的请求条数：宿主侧日志据此证明"手机确实问过"，
  // 而不是看界面猜。
  std::uint64_t file_list_requests_handled() const noexcept {
    return file_list_requests_handled_;
  }
  std::uint64_t file_get_requests_handled() const noexcept { return file_get_requests_handled_; }
  std::uint64_t keyframe_requests_sent() const noexcept { return keyframe_requests_sent_; }
  std::uint64_t keyframe_requests_received() const noexcept { return keyframe_requests_received_; }
  std::uint64_t viewport_sent() const noexcept { return viewport_sent_; }
  std::uint64_t viewport_received() const noexcept { return viewport_received_; }
  std::uint64_t viewport_acks_sent() const noexcept { return viewport_acks_sent_; }
  std::uint64_t viewport_acks_received() const noexcept { return viewport_acks_received_; }
  std::uint64_t errors_sent() const noexcept { return errors_sent_; }
  // 收到的 session.error 条数（含致命）。与 errors_sent() 成对：只记一个方向时，
  // 「对面在报错」与「我们在报错」在日志里长得一样。
  std::uint64_t errors_received() const noexcept { return errors_received_; }
  // 会话控制（schema_rev 12）的计数器：请求数、收到的 ack 数、因「认不出的消息」
  // 回过的 VERSION_UNSUPPORTED 数。第三个是「版本偏斜」唯一的线上证据。
  std::uint64_t control_requests_handled() const noexcept { return control_requests_handled_; }
  std::uint64_t camera_requests_handled() const noexcept { return camera_requests_handled_; }
  std::uint64_t control_acks_received() const noexcept { return control_acks_received_; }
  std::uint64_t unsupported_messages() const noexcept { return unsupported_messages_; }
  // 其中**没有回** VERSION_UNSUPPORTED 的条数（被限速压下去的）。
  // 与 unsupported_messages() 成对：只记一个数时，「对端发了 100 条我不认识的消息」与
  // 「我只回了 1 条」在日志里分不开，而这两件事的处置完全不同。
  std::uint64_t unsupported_replies_suppressed() const noexcept {
    return unsupported_replies_suppressed_;
  }
  const std::vector<ReleaseEvent>& releases() const noexcept { return releases_; }
  const std::vector<std::string>& roles() const noexcept { return roles_; }
  const std::string& active_direction() const noexcept { return active_direction_; }

  void SetInputHandler(InputHandler handler) { input_handler_ = std::move(handler); }
  void SetTextHandler(TextHandler handler) { text_handler_ = std::move(handler); }
  void SetInputStatsHandler(InputStatsHandler handler) {
    input_stats_handler_ = std::move(handler);
  }
  void SetVideoFeedbackHandler(VideoFeedbackHandler handler) {
    video_feedback_handler_ = std::move(handler);
  }
  void SetStatsHandler(StatsHandler handler) { stats_handler_ = std::move(handler); }
  void SetReleaseHandler(ReleaseHandler handler) { release_handler_ = std::move(handler); }
  void SetErrorHandler(ErrorHandler handler) { error_handler_ = std::move(handler); }
  void SetFileOfferHandler(FileOfferHandler handler) { file_offer_handler_ = std::move(handler); }
  void SetFileAcceptHandler(FileAcceptHandler handler) { file_accept_handler_ = std::move(handler); }
  void SetFileRejectHandler(FileRejectHandler handler) { file_reject_handler_ = std::move(handler); }
  void SetFileChunkHandler(FileChunkHandler handler) { file_chunk_handler_ = std::move(handler); }
  void SetFileDoneHandler(FileDoneHandler handler) { file_done_handler_ = std::move(handler); }
  void SetFileCancelHandler(FileCancelHandler handler) { file_cancel_handler_ = std::move(handler); }
  void SetFileListHandler(FileListHandler handler) { file_list_handler_ = std::move(handler); }
  void SetFileGetHandler(FileGetHandler handler) { file_get_handler_ = std::move(handler); }
  void SetClipboardHandler(ClipboardHandler handler) { clipboard_handler_ = std::move(handler); }
  void SetClipboardGetHandler(ClipboardGetHandler handler) {
    clipboard_get_handler_ = std::move(handler);
  }
  void SetClipboardDataHandler(ClipboardDataHandler handler) {
    clipboard_data_handler_ = std::move(handler);
  }
  void SetFileChannelHandler(FileChannelHandler handler) {
    file_channel_handler_ = std::move(handler);
  }
  void SetFileListResponseHandler(FileListResponseHandler handler) {
    file_list_response_handler_ = std::move(handler);
  }
  void SetFileGetResponseHandler(FileGetResponseHandler handler) {
    file_get_response_handler_ = std::move(handler);
  }
  void SetFileMkdirHandler(FileMkdirHandler handler) { file_mkdir_handler_ = std::move(handler); }
  void SetFileDeleteHandler(FileDeleteHandler handler) {
    file_delete_handler_ = std::move(handler);
  }
  void SetFileMoveHandler(FileMoveHandler handler) { file_move_handler_ = std::move(handler); }
  void SetFileRenameHandler(FileRenameHandler handler) {
    file_rename_handler_ = std::move(handler);
  }
  void SetFileStatHandler(FileStatHandler handler) { file_stat_handler_ = std::move(handler); }
  void SetFileCopyStartHandler(FileCopyStartHandler handler) {
    file_copy_start_handler_ = std::move(handler);
  }
  void SetFileCopyProgressHandler(FileCopyProgressHandler handler) {
    file_copy_progress_handler_ = std::move(handler);
  }
  void SetFileCopyDoneHandler(FileCopyDoneHandler handler) {
    file_copy_done_handler_ = std::move(handler);
  }
  void SetFileMkdirResponseHandler(FileMkdirResponseHandler handler) {
    file_mkdir_response_handler_ = std::move(handler);
  }
  void SetFileDeleteResponseHandler(FileDeleteResponseHandler handler) {
    file_delete_response_handler_ = std::move(handler);
  }
  void SetFileMoveResponseHandler(FileMoveResponseHandler handler) {
    file_move_response_handler_ = std::move(handler);
  }
  void SetFileRenameResponseHandler(FileRenameResponseHandler handler) {
    file_rename_response_handler_ = std::move(handler);
  }
  void SetFileStatResponseHandler(FileStatResponseHandler handler) {
    file_stat_response_handler_ = std::move(handler);
  }
  void SetFileCopyStartResponseHandler(FileCopyStartResponseHandler handler) {
    file_copy_start_response_handler_ = std::move(handler);
  }
  void SetStartHandler(StartHandler handler) { start_handler_ = std::move(handler); }
  void SetInputAckHandler(InputAckHandler handler) { input_ack_handler_ = std::move(handler); }
  void SetKeyframeRequestHandler(KeyframeRequestHandler handler) {
    keyframe_handler_ = std::move(handler);
  }
  void SetKeyframeSentHandler(KeyframeSentHandler handler) {
    keyframe_sent_handler_ = std::move(handler);
  }
  void SetConfigHandler(ConfigHandler handler) { config_handler_ = std::move(handler); }
  void SetViewportHandler(ViewportHandler handler) { viewport_handler_ = std::move(handler); }
  void SetViewportAckHandler(ViewportAckHandler handler) {
    viewport_ack_handler_ = std::move(handler);
  }
  void SetCursorHandler(CursorHandler handler) { cursor_handler_ = std::move(handler); }
  void SetCursorShapeHandler(CursorShapeHandler handler) {
    cursor_shape_handler_ = std::move(handler);
  }
  void SetCursorShapeRequestHandler(CursorShapeRequestHandler handler) {
    cursor_shape_request_handler_ = std::move(handler);
  }
  void SetCursorFallbackHandler(CursorFallbackHandler handler) {
    cursor_fallback_handler_ = std::move(handler);
  }
  void SetCameraListHandler(CameraListHandler handler) { camera_list_handler_ = std::move(handler); }
  void SetCameraStateHandler(CameraStateHandler handler) {
    camera_state_handler_ = std::move(handler);
  }
  void SetCameraStartHandler(CameraStartHandler handler) {
    camera_start_handler_ = std::move(handler);
  }
  void SetCameraStopHandler(CameraStopHandler handler) {
    camera_stop_handler_ = std::move(handler);
  }
  void SetAudioListHandler(AudioListHandler handler) { audio_list_handler_ = std::move(handler); }
  void SetAudioStateHandler(AudioStateHandler handler) { audio_state_handler_ = std::move(handler); }
  void SetAudioStartHandler(AudioStartHandler handler) {
    audio_start_handler_ = std::move(handler);
  }
  void SetAudioStopHandler(AudioStopHandler handler) { audio_stop_handler_ = std::move(handler); }
  void SetHostAudioHandler(HostAudioHandler handler) { host_audio_handler_ = std::move(handler); }
  void SetHostAudioStateHandler(HostAudioStateHandler handler) {
    host_audio_state_handler_ = std::move(handler);
  }
  // 画面开关（schema_rev 36，NYCD-433 任务 B）：关 = 被控端停采/停编/停发，开 = 恢复。
  // 没有应答消息：开关是幂等的事实，被控端照单执行 —— 画面这一路没有独立的授权方
  // （与 camera/audio 的「等回包才改状态」不同，那里存在拒绝的可能）。
  void SetVideoEnableHandler(VideoEnableHandler handler) {
    video_enable_handler_ = std::move(handler);
  }
  void SetLockScreenHandler(LockScreenHandler handler) { lock_screen_handler_ = std::move(handler); }
  void SetPrivacyScreenHandler(PrivacyScreenHandler handler) {
    privacy_screen_handler_ = std::move(handler);
  }
  void SetPrivacyScreenAckHandler(PrivacyScreenAckHandler handler) {
    privacy_screen_ack_handler_ = std::move(handler);
  }
  void SetLockScreenAckHandler(LockScreenAckHandler handler) {
    lock_screen_ack_handler_ = std::move(handler);
  }
  void SetLockStateHandler(LockStateHandler handler) { lock_state_handler_ = std::move(handler); }
  void SetLockShareStateHandler(LockShareStateHandler handler) {
    lock_share_state_handler_ = std::move(handler);
  }
  // 仅测试用：生产走 SetAsyncUnlockHandler（同步 handler 会占住会话循环，见下）。
  void SetUnlockHandler(UnlockHandler handler) { unlock_handler_ = std::move(handler); }

  // 异步解锁：handler 在**工作线程**里跑，ack 由会话循环在下一拍 Pump 里发出。
  //
  // 为什么必须异步：2026-12-21 窗口 4 的 W3-host.log 里，同步 handler 把会话循环占了
  // 9.6 秒（`host_slow_tick dur_us=9611063` / `host_slow_loop pump_us=9611063`），期间
  // 既不 Tick 也不读对端心跳，`peer_idle_ms` 涨到 9185 —— 传输层按 heartbeat×miss=9s
  // 判死对端，通道关闭，循环下一拍走 `release_all("通道关闭")` → `serve_session_end`，
  // 用户被踢回主页。失败要等满 9s、成功秒回，所以**只有失败路径会断**。
  // 把 handler 挪出循环之后，失败只是「这次没解开」，通道与画面都还在，可以重试。
  using UnlockCompletion = std::function<void(const protocol::UnlockAck&)>;
  using AsyncUnlockHandler = std::function<void(const protocol::Unlock&, UnlockCompletion)>;
  void SetAsyncUnlockHandler(AsyncUnlockHandler handler) {
    async_unlock_handler_ = std::move(handler);
  }
  void SetUnlockServiceHandler(UnlockServiceHandler handler) {
    unlock_service_handler_ = std::move(handler);
  }
  void SetUnlockServiceStateHandler(UnlockServiceStateHandler handler) {
    unlock_service_state_handler_ = std::move(handler);
  }
  void SetUnlockAckHandler(UnlockAckHandler handler) {
    unlock_ack_handler_ = std::move(handler);
  }

  // 幂等：每个方向各发一次 LocalClose，然后关通道。
  void Close();

 private:
  bool IsMedia(std::size_t size) const;
  void HandleJson(std::string_view body, std::uint64_t now_ms);
  // 文件族/写操作族解码失败的那一行（R-06）。#79（FileOpsMsg 漏 `ok`）里两端日志都干净，
  // 现场能拿到的只有「客户端超时」——因为 `dropped_messages_` 加了 57 次却没人读。
  // 只打**键名**不打值：文件族的每条消息都带路径/文件名/内容，日志会被拷走。
  // 限速在实现里（坏版本对端会按帧率重推同一条消息，不限速时"记下来"本身会拖死会话）。
  void LogDecodeDropped(const char* kind, const json::Value& root);
  void HandleInput(const protocol::Input& input, std::uint64_t now_ms);
  // session.text 的接收处理。与 HandleInput 共用同一套方向/租约判定：
  // 文本注入和鼠标键盘属于同一类「输入动作」，不能出现「按键要租约、文本不要租约」
  // 的双重标准，否则租约就形同虚设。
  void HandleText(const protocol::Text& text, std::uint64_t now_ms);
  // session.error 的接收处理：分类（致命 / 可继续），非致命只上报。
  void HandlePeerError(const protocol::Error& error, std::uint64_t now_ms);
  // 所有出站消息的唯一出口：有队列就按类入队，没有就直发 Channel。
  Status SendPayload(ByteSpan payload,
                     transport::SendClass cls = transport::SendClass::Reliable);
  // 「发不出去留一行」的统一出口：一批 Send* 每个都写一遍同段日志，格式一处错就对不上，
  // 而这个日志是「自适应/恢复为什么不生效」唯一能查到原因的地方。
  Status LogSendFailure(const Status& sent, const char* what);
  void Fire(const std::string& direction, ReleaseCause cause, std::uint64_t now_ms);
  void FireBoth(ReleaseCause cause, std::uint64_t now_ms);
  void Touch(const std::string& direction, std::uint64_t now_ms);
  std::string DirectionForStream(std::uint8_t stream_id) const;
  std::string InboundInputDirection() const;
  media::VideoReceiver* ReceiverFor(const std::string& direction);
  // 把各方向收包器的「要重同步」逐条变成线上 keyframe_request。
  void PumpReceiverKeyframeRequests();

  transport::Channel& channel_;
  Clock& clock_;
  PeerSessionConfig config_;
  SessionPhase phase_{SessionPhase::Idle};
  std::string last_error_code_;
  bool peer_bye_{false};
  bool local_closed_{false};
  std::vector<std::string> roles_;
  std::string active_direction_;

  InputHandler input_handler_;
  TextHandler text_handler_;
  InputStatsHandler input_stats_handler_;
  VideoFeedbackHandler video_feedback_handler_;
  StatsHandler stats_handler_;
  StartHandler start_handler_;
  InputAckHandler input_ack_handler_;
  KeyframeRequestHandler keyframe_handler_;
  KeyframeSentHandler keyframe_sent_handler_;
  ConfigHandler config_handler_;
  ViewportHandler viewport_handler_;
  ViewportAckHandler viewport_ack_handler_;
  CursorHandler cursor_handler_;
  CursorShapeHandler cursor_shape_handler_;
  CursorShapeRequestHandler cursor_shape_request_handler_;
  CursorFallbackHandler cursor_fallback_handler_;
  ReleaseHandler release_handler_;
  ErrorHandler error_handler_;
  LockScreenHandler lock_screen_handler_;
  PrivacyScreenHandler privacy_screen_handler_;
  PrivacyScreenAckHandler privacy_screen_ack_handler_;
  LockScreenAckHandler lock_screen_ack_handler_;
  LockStateHandler lock_state_handler_;
  LockShareStateHandler lock_share_state_handler_;
  UnlockHandler unlock_handler_;
  AsyncUnlockHandler async_unlock_handler_;
  // 工作线程与会话循环之间唯一的交接点：worker 把 ack 放进队列，Pump 取走并发送。
  // 用 shared_ptr 是因为 worker 可能比会话活得久（解锁最长 30s）：会话先走时队列跟着
  // 最后一个持有者销毁，ack 被丢弃，不会写进一条已经关掉的通道。
  struct UnlockAckQueue {
    std::mutex mutex;
    std::vector<protocol::UnlockAck> acks;
    std::atomic<bool> busy{false};
  };
  std::shared_ptr<UnlockAckQueue> unlock_ack_queue_{std::make_shared<UnlockAckQueue>()};
  UnlockServiceHandler unlock_service_handler_;
  UnlockServiceStateHandler unlock_service_state_handler_;
  UnlockAckHandler unlock_ack_handler_;
  FileOfferHandler file_offer_handler_;
  FileAcceptHandler file_accept_handler_;
  FileRejectHandler file_reject_handler_;
  FileChunkHandler file_chunk_handler_;
  FileDoneHandler file_done_handler_;
  FileCancelHandler file_cancel_handler_;
  FileListHandler file_list_handler_;
  FileMkdirHandler file_mkdir_handler_;
  FileDeleteHandler file_delete_handler_;
  FileMoveHandler file_move_handler_;
  FileRenameHandler file_rename_handler_;
  FileStatHandler file_stat_handler_;
  FileCopyStartHandler file_copy_start_handler_;
  FileCopyProgressHandler file_copy_progress_handler_;
  FileCopyDoneHandler file_copy_done_handler_;
  FileMkdirResponseHandler file_mkdir_response_handler_;
  FileDeleteResponseHandler file_delete_response_handler_;
  FileMoveResponseHandler file_move_response_handler_;
  FileRenameResponseHandler file_rename_response_handler_;
  FileStatResponseHandler file_stat_response_handler_;
  FileCopyStartResponseHandler file_copy_start_response_handler_;
  FileGetHandler file_get_handler_;
  FileChannelHandler file_channel_handler_;
  ClipboardHandler clipboard_handler_;
  ClipboardGetHandler clipboard_get_handler_;
  ClipboardDataHandler clipboard_data_handler_;
  FileListResponseHandler file_list_response_handler_;
  FileGetResponseHandler file_get_response_handler_;
  std::uint64_t file_list_requests_handled_{0};
  std::uint64_t file_get_requests_handled_{0};
  transport::SendQueue* send_queue_{nullptr};
  CameraListHandler camera_list_handler_;
  CameraStateHandler camera_state_handler_;
  CameraStartHandler camera_start_handler_;
  CameraStopHandler camera_stop_handler_;
  std::uint64_t camera_requests_handled_{0};
  AudioListHandler audio_list_handler_;
  AudioStateHandler audio_state_handler_;
  AudioStartHandler audio_start_handler_;
  AudioStopHandler audio_stop_handler_;
  HostAudioHandler host_audio_handler_;
  VideoEnableHandler video_enable_handler_;
  HostAudioStateHandler host_audio_state_handler_;

  std::vector<std::uint8_t> incoming_;
  std::map<std::string, std::unique_ptr<media::VideoReceiver>> receivers_;
  // VideoReceiver 内部按流各留一帧 ready；一次 Pump 可能收多帧，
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
  std::uint64_t dropped_messages_{0};
  // 解码失败日志的限速状态（R-06）：窗口起点、窗口内剩余配额、本窗口被压掉的条数。
  std::uint64_t decode_drop_log_window_ms_{0};
  std::uint64_t decode_drop_log_budget_{kDecodeDropLogBurst};
  std::uint64_t decode_drop_log_suppressed_{0};
  std::uint64_t keyframe_requests_sent_{0};
  std::uint64_t control_requests_handled_{0};
  std::uint64_t control_acks_received_{0};
  std::uint64_t unsupported_messages_{0};
  std::uint64_t unsupported_replies_suppressed_{0};
  // 上一条 VERSION_UNSUPPORTED 发出的时刻（单调时钟，来自 Pump 的 now_ms）。
  // has_ 为 false = 还没回过：第一条必须回，否则现场一点反馈都没有。
  bool unsupported_replied_{false};
  std::uint64_t last_unsupported_reply_ms_{0};
  std::uint64_t keyframe_requests_received_{0};
  // 可视区（schema_rev 22）的四条计数：两个方向各发/收一份。分开记是为了回答
  // 「主控端报了几次、被控端回了几次」—— 只记总数时，"对面从不回 ack"与"我们从不发"
  // 看起来一模一样。
  std::uint64_t viewport_sent_{0};
  std::uint64_t viewport_received_{0};
  std::uint64_t viewport_acks_sent_{0};
  std::uint64_t viewport_acks_received_{0};
  std::uint64_t errors_sent_{0};
  std::uint64_t errors_received_{0};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_PEER_SESSION_HPP_
