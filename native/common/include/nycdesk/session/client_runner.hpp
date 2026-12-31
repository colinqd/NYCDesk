// Client 侧会话运行器（P1-3）：拨号 → 发 N 条 Input → 收回声 → 校验顺序与不丢。
//
// 为什么"发完就走"不算验收：那只能证明写进内核成功。P1-3 要证的是**对端真的解出来了**，
// 所以每条都要等回声、比对 seq，并按 seq 记 RTT —— 丢一条、乱一条，统计里立刻露出来。

#ifndef NYCDESK_SESSION_CLIENT_RUNNER_HPP_
#define NYCDESK_SESSION_CLIENT_RUNNER_HPP_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/audio_client.hpp"
#include "nycdesk/session/file_channel.hpp"
#include "nycdesk/session/clipboard_bridge.hpp"
#include "nycdesk/session/file_transfer.hpp"
#include "nycdesk/session/cursor_client.hpp"
#include "nycdesk/session/link_info.hpp"
#include "nycdesk/session/session_budget.hpp"
#include "nycdesk/session/session_control.hpp"
#include "nycdesk/session/video_enable_control.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/relay.hpp"
#include "nycdesk/transport/session_tls.hpp"

namespace nycdesk {
namespace media {
struct DecodedFrame;  // 只在此处作为回调参数的前向声明，避免引入解码器实现头。
}
namespace session {

class PeerSession;      // 文件互传桥只在这个 TU 里碰它，头文件不必引入实现头。
class FileTransferBridge;
class FileManagerBridge;
class RecordingControl;

// 运行时输入注入队列（会话存活期间由 UI 线程写入、会话线程泵出）。
//
// 纪律：
//   * 只搬运 protocol::Input，不做协议编解码（编码仍由 RunClient 用 EncodeInput 完成）；
//   * seq 由本类分配，保证一条会话内单调递增（host 侧据此去重/判序）；
//   * 默认不挂载（ClientConfig::injector 为空），CLI/一次性会话行为完全不变。
class InputInjector {
 public:
  explicit InputInjector(std::size_t capacity = 512u)
      : capacity_(capacity == 0u ? 1u : capacity) {}

  // UI 线程：入队一条已填字段（seq 由本类覆盖）的输入。
  // 容量满时按安全策略丢弃最旧项：无副作用的单项事件优先丢；其次丢任意
  // toggle down；绝不丢弃 toggle up（丢 up 会让 host 卡键）。
  void Push(protocol::Input event) {
    std::lock_guard<std::mutex> lock(mutex_);
    event.seq = next_seq_++;
    queue_.push_back(std::move(event));
    while (queue_.size() > capacity_) {
      DropOldestSafe();
    }
  }

  // 会话线程：只读查看队首；队列空返回 false。Pop 与 Peek 之间 seq 不变。
  bool Peek(protocol::Input* out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.empty()) {
      return false;
    }
    if (out != nullptr) {
      *out = queue_.front();
    }
    return true;
  }

  void Pop() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!queue_.empty()) {
      queue_.pop_front();
    }
  }

  // 会话线程：队满兜底丢弃过 toggle up 时取出一次 ReleaseAll 请求（置 *out 并返回 true）。
  // **队列非空时拒绝**（不改标志、不分配 seq）：队列空判定与 seq 分配在同一把锁内，
  // 避免 UI 线程在 pump「判定已排空」与「取 ReleaseAll」之间插入的事件拿到更小 seq
  // 却被后发，导致 host 的 seq 窗口把它判 stale。无请求或队列未空返回 false。
  bool TakeReleaseAllIfPending(protocol::Input* out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!release_all_pending_ || !queue_.empty()) {
      return false;
    }
    release_all_pending_ = false;
    if (out != nullptr) {
      protocol::Input event{};
      event.kind = protocol::InputKind::ReleaseAll;
      event.seq = next_seq_++;
      *out = event;
    }
    return true;
  }

  // 会话线程：发送失败（通道 Busy）时把请求放回，下一拍照送一次。
  void MarkReleaseAllPending() {
    std::lock_guard<std::mutex> lock(mutex_);
    release_all_pending_ = true;
  }

  // ---- 文本通道（session.text）----
  //
  // 与 Input 队列**刻意分开**，不只是"代码整洁"：
  //   1. seq 空间必须独立。共用会让文本把输入的 seq 窗口推高，随后到达的输入
  //      被 host 判为 stale 丢弃（表现为"打了字之后鼠标就不动了"，且极难复现）。
  //   2. 丢弃策略必须不同。Input 可以安全丢（丢 up 有 ReleaseAll 兜底，丢 down
  //      无副作用）；文本**没有配对语义**，丢一次就是永久缺字，只能拒收让调用方重试。
  //   所以这里用独立队列 + 独立 seq + 队满即拒（不丢旧项）。

  // UI 线程：入队一段文本。队满返回 false（调用方应重试，不得静默丢弃）。
  bool PushText(protocol::Text text) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (text_queue_.size() >= text_capacity_) {
      return false;
    }
    text.seq = next_text_seq_++;
    text_queue_.push_back(std::move(text));
    return true;
  }

  // 会话线程：只读查看文本队首；队列空返回 false。
  bool PeekText(protocol::Text* out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (text_queue_.empty()) {
      return false;
    }
    if (out != nullptr) {
      *out = text_queue_.front();
    }
    return true;
  }

  void PopText() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!text_queue_.empty()) {
      text_queue_.pop_front();
    }
  }

  std::size_t text_pending() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return text_queue_.size();
  }

  // 会话线程：现在能不能发文本帧（输入队列必须已经排空）。
  //
  // 为什么需要这条约束：两条通道各有独立队列，发送循环也是两个。输入队列因为背压
  // 停在队首时，文本循环照样把文本发出去 —— 被控端于是「先看到上屏的字符、再看到那条
  // Key 帧」，两条路各打一次，用户看到的是多一个字符。跨通道的顺序只能靠发送端保证，
  // 而被控端手里没有「这条文本是不是那条键的副本」以外的任何凭据（去重靠 covered_key，
  // 那是补丁，不是顺序）。
  bool TextMayProceed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.empty();
  }

 private:
  static bool IsToggle(const protocol::Input& event) {
    return event.kind == protocol::InputKind::MouseButton ||
           event.kind == protocol::InputKind::Key;
  }

  static bool IsToggleDown(const protocol::Input& event) {
    return IsToggle(event) && event.down;
  }

  // 调用方必须持有 mutex_。
  // 不变量：正常路径（段1/段2）绝不丢弃任何 toggle up，因此不会出现「队列里保留了
  // down、却把对应 up 丢了」。丢 down 永远安全：host 没收到 down，后续孤立的 up 只会
  // 被忽略。唯一的 up 丢弃发生在段3 极端兜底，且必然伴随一条 ReleaseAll 复位（见下）。
  // 三段策略（每段从队首往后扫，命中第一条即丢并返回，故每次只丢一条）：
  //   段1 非 toggle（MouseMove / MouseWheel / ReleaseAll）单项丢：无副作用。
  //   段2 任意 toggle down 单项丢：配对 up 无论仍在队列还是已发出都安全（前者变
  //       孤立 up 被 host 忽略，后者 host 从未按下）。
  //   段3 兜底（理论上不可达，仅在「up 的 down 都已发出」时命中）：队列只剩 up，
  //       pop_front 丢最旧 up —— 它的 down 已发给 host，host 可能卡键，故置
  //       release_all_pending_，由 pump 段在队列排空后补发一条 ReleaseAll 复位。
  void DropOldestSafe() {
    for (std::size_t i = 0; i < queue_.size(); ++i) {
      if (!IsToggle(queue_[i])) {
        queue_.erase(queue_.begin() + static_cast<std::ptrdiff_t>(i));
        return;
      }
    }
    for (std::size_t i = 0; i < queue_.size(); ++i) {
      if (IsToggleDown(queue_[i])) {
        queue_.erase(queue_.begin() + static_cast<std::ptrdiff_t>(i));
        return;
      }
    }
    queue_.pop_front();
    release_all_pending_ = true;
  }

  mutable std::mutex mutex_;
  std::deque<protocol::Input> queue_;
  std::size_t capacity_;
  std::uint32_t next_seq_{0};
  bool release_all_pending_{false};

  // 文本队列：容量小于输入队列（文本是整段发送，不需要那么深的缓冲），
  // seq 独立编号，队满拒收而非丢弃。
  std::deque<protocol::Text> text_queue_;
  std::size_t text_capacity_{64u};
  std::uint32_t next_text_seq_{0};
};

// 会话级目标屏选择（多屏）：UI 线程写，会话线程看到变更后发一条 session.start
// 请求被控端把采集目标换到那块屏。
//
// 为什么是「一个原子 id + 脏标志」而不是队列：用户连点两次屏表只该落到最后一块屏，
// 中间那块屏的 START 没有任何价值，发出去只会让被控端白重建两次采集（每次都是
// 完整的一份捕获会话 + 关键帧）。
//
// 为什么切屏必须同时改采集目标：只改 session.input.display_id 会把点击投到一块
// **画面里看不见**的屏上——用户看不到自己点到哪，这一步比不切更糟。
class DisplayTarget {
 public:
  explicit DisplayTarget(std::uint32_t display_id = 0) : display_id_(display_id) {}

  // UI 线程：请求切到某块屏。值与「还没发出去」的标志在同一把锁里更新。
  void Set(std::uint32_t display_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    display_id_ = display_id;
    pending_ = true;
  }

  // 会话线程：取出待发送的目标屏；没有变更返回 false。
  bool TakePending(std::uint32_t* out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!pending_) {
      return false;
    }
    pending_ = false;
    if (out != nullptr) {
      *out = display_id_;
    }
    return true;
  }

  // 会话线程：这条 START 没发出去（通道忙）。重新挂起，下一拍照最新值重发。
  void MarkPending() {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_ = true;
  }

  std::uint32_t current() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return display_id_;
  }

 private:
  mutable std::mutex mutex_;
  std::uint32_t display_id_{0};
  bool pending_{false};
};

// 摄像头起停请求（主控端按钮 → 会话线程）。
//
// 为什么不是「直接调一次 SendCameraStart」：FFI 暴露的是**线程安全**的 C 入口，而
// SendCameraStart 只能在会话线程上碰通道。与 DisplayTarget 同形：UI 线程登记请求，
// 会话线程每拍取一次。差别只在请求有两个方向（起/停）且带一组起流参数。
struct CameraRequest {
  bool start{false};
  std::string camera_id;  // 空 = 让被控端选第一台
  std::uint16_t width{0};
  std::uint16_t height{0};
  std::uint16_t fps{0};
  std::uint32_t kbps{0};
};

class CameraControl {
 public:
  // UI 线程：请求起流。同一把锁里写参数与「待发送」标志，避免会话线程拿到
  // 上一组参数却以为是这一次的。
  void RequestStart(const CameraRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    request_ = request;
    request_.start = true;
    pending_ = true;
  }

  // UI 线程：请求停流。camera_id 留空 = 被控端停当前那台。
  void RequestStop() {
    std::lock_guard<std::mutex> lock(mutex_);
    request_ = CameraRequest{};
    request_.start = false;
    pending_ = true;
  }

  // 会话线程：取出待发送的请求；没有返回 false。
  bool TakePending(CameraRequest* out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!pending_) {
      return false;
    }
    pending_ = false;
    if (out != nullptr) {
      *out = request_;
    }
    return true;
  }

  // 会话线程：这条请求没发出去（通道忙）。重新挂起，下一拍照最新值重发。
  void MarkPending() {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_ = true;
  }

 private:
  mutable std::mutex mutex_;
  CameraRequest request_{};
  bool pending_{false};
};

// 停流请求的 camera_id 是判别键（schema 里 required 且非空）：空串会被对端解码器直接拒掉，
// 停流请求静默丢失、被控端摄像头一直开着（2026-12-25 实测：关窗后宿主 camera_live 照旧）。
// 优先用对端 camera_state 回报的实际 id；还没收到回报时退回起流请求里带的 id。
inline protocol::CameraStop MakeCameraStop(const protocol::CameraState& last_state,
                                           const std::string& requested_id) {
  protocol::CameraStop stop{};
  stop.camera_id = !last_state.camera_id.empty() ? last_state.camera_id : requested_id;
  return stop;
}

// 可视区切换的主动驱动（schema_rev 22 的验收入口）。
//
// 为什么放在 client runner 而不是另写一个「测量程序」：首帧延迟、单次切换的 IDR 颗数、
// 1:1 命中三件事都只能在本端**解码之后**才成立（收到字节 ≠ 画出新分辨率的像素）。一个
// 旁路程序要么复制一条收帧/解码链路（那就是第二套实现，测的也不是产品路径），要么只能
// 量到"发出去"为止 —— 后者正是本轮之前只有代码保证、没有数字的原因。
//
// 语义：以 settle_ms 预热（先让基线帧流起来，否则第一次切换没有"旧分辨率"可对比），
// 然后按 interval_ms 的节拍依次发 rects 里的矩形，循环 repeat 轮；每一轮结束打印一行
// `viewport_switch`（sent/ack/首帧新分辨率/本窗关键帧数），供脚本取中位数与 p95。
struct ViewportProbe {
  bool enabled{false};
  // 采集帧尺寸：归一化坐标的基准。必须与宿主实际采集尺寸一致，否则矩形会整体偏移。
  std::uint32_t source_width{0};
  std::uint32_t source_height{0};
  // 可视区矩形（**采集帧像素**）。空 = 参数错误（调用方应在 CLI 层就拒绝）。
  struct Rect {
    std::uint32_t x{0};
    std::uint32_t y{0};
    std::uint32_t width{0};
    std::uint32_t height{0};
  };
  std::vector<Rect> rects;
  // 本地缩放倍数（1.0 = 1:1）。只影响 device_px_* 的推算，与宿主判据同口径。
  double scale{1.0};
  // 可视区在本端设备上的像素尺寸（0 = 按 scale 推算）。1:1 命中要求它等于矩形像素。
  std::uint32_t device_px_width{0};
  std::uint32_t device_px_height{0};
  std::uint32_t repeat{1};
  std::uint32_t interval_ms{1000};
  std::uint32_t settle_ms{1500};
  // 目标码率 / fps：只写进 `viewport_probe` 那一行，用来把"这次测量按哪一档跑"和数字
  // 钉在同一条日志里。实际编码档位由宿主 --bitrate/--fps 决定 —— 会话中的 session.config
  // 在宿主侧只做能力校验、不重配编码器，发过去只会多一条无消费者的消息（而且能力未探测时
  // 宿主会回 CAPABILITY_UNSUPPORTED，那会把会话当 bye 关掉，见报告 §5）。
  std::uint32_t bitrate_kbps{0};
  std::uint32_t fps{0};
};

struct ClientConfig {
  transport::Endpoint endpoint{};
  transport::ChannelConfig channel;
  // P2P 会话通道的 TLS 策略（默认开启）。取舍见 transport/session_tls.hpp：
  // 这条通道承载屏幕内容与键鼠，明文只有显式 --insecure-plaintext 才允许。
  transport::SessionTlsConfig tls;
  std::uint32_t count{1};        // 发多少条并等回声
  // 建立阶段的几个窗口全部从这一处取（派生关系见 session_budget.hpp）。打洞那一份由壳
  // 用它构造打洞回调的 PunchConfig，其余三个在 RunClient 里取。
  SessionBudget budget{SessionBudget::Default()};
  // 整轮（会话内）超时，不是建立阶段的窗口。默认跟总预算同量级：一条会话既然能在
  // budget.total_ms 内建立起来，给它同样的时间跑完这一轮是唯一不互相打架的口径。
  std::uint32_t timeout_ms{SessionBudget::Default().total_ms};
  // 反证模式：发一条 **max_message_bytes + 1** 的消息，断言被本地拒收（InvalidArgument）。
  // 用来证明"上限真的生效"，而不是"上限写在头文件里没人用"。
  bool oversize_probe{false};
  // E2：非空时在业务消息前与宿主做 SRP-6a 配对（直连场景；走信令时由 --via-signaling 单独处理）。
  std::string srp_code;

  // ---- P1-5 会话端到端：视频接收 ----
  // >0 时走收帧模式：收满 N 帧后打印 video_rx 并发 Bye 退出（不再跑 Input 回声逻辑）。
  std::uint32_t frames{0};
  // >0 时改按时长收（E6 长稳）：与 frames 同时给时以「先到者」为准。
  // 长稳期间客户端不进注入路径，只收帧、只打进度行。
  std::uint32_t receive_sec{0};
  // 接收端限速（kbps，0 = 不限）：只服务弱网复现。它不是"丢包模拟"——本端按这个速率
  // 读 socket，TCP 流控会把压力真的传回被控端，于是「队列堆积 → 丢旧帧 → 降档」整条链
  // 都是真的（2026-11-30 用 24 KB/s ≈ 192 kbps 复现用户家里的链路）。
  std::uint32_t max_recv_kbps{0};
  // 是否上报 video_feedback（默认 true）。关掉 = 模拟"老客户端"：被控端必须回落到
  // 固定码率（schema_rev 17 的行为），这条是兼容性回归的开关。
  bool video_feedback{true};
  // 长稳进度行 `video_progress ...` 的间隔（秒）。0 = 不打进度行（普通冒烟保持安静）。
  std::uint32_t stats_interval_sec{0};
  // 非空时把第一帧（save_frame_last 时最后一帧）写成 BMP。
  std::string save_frame;
  bool save_frame_last{false};
  // 非空时与解码帧逐帧比较，打印 video_quality。
  std::string reference_bmp;

  // ---- 光标通道（schema_rev 26，NYCD-201）----
  // 非空 = 本端接收光标通道的消息并维护 [session::CursorClient]。谁持有它谁决定 UI：
  // 桌面壳经 FFI 轮询快照画本地光标，CLI 只打 `cursor_rx` 读数。
  // 空指针 = 不发起、不消费（老行为，一条光标消息都不会被处理）。
  CursorClient* cursor_client{nullptr};

  // 可视区切换驱动与验收测量（schema_rev 22）。enabled=false 时整段不进，
  // 既有 CLI/FFI 行为逐字节不变。
  ViewportProbe viewport;

  // 日志关联标识（如信令分配/客户端生成的会话号）。运行器只把它的 SHA-256 摘要
  // 写进结构化日志，原文既不落盘也不进摘要行（P2-B2）。
  std::string session_id;

  // ---- W2.4：经中继进入会话 ----
  // relay.configured() 时不再直连 endpoint，而是先向中继拨号（票据前导），再在
  // 这条流上做会话 TLS（仍端到端，中继看不到明文）。
  //
  // 代价必须写明：票据一次性，所以**中继会话不会自动重连成功** —— channel 的重试
  // 会以 replay 被中继拒掉，最终落到 Closed。重连的唯一正确做法是回到信令服务
  // 重新申请授权（新票据），即下面两个字段：非空时建链失败会换票再拨，退避与
  // 次数上限按 relay_retry 走；为空即"一次性会话"（旧行为，断链即终态）。
  //
  // 注意分工：这里的刷新只覆盖"建链阶段"。会话跑起来之后断链，会在 relay 模式下
  // 由 channel 直接落到 Closed 交回调用方（不做透明重连，因为旧票已作废），
  // 由壳重新调用本函数 —— 这样"重连要换票"这条语义只有一处实现。
  transport::RelayEndpoint relay;
  transport::RelayRefreshFn relay_refresh;
  transport::RelayRetryPolicy relay_retry;

  // ---- UDP 打洞（NYCD-158）：比中继少一整跳的那条路 ----
  //
  // 非空时在**拨号之前**先试一次打洞：Ok 且 *out 非空 = 一条已打通的通道（打洞与可靠流
  // 都在回调里做完），本函数拿它跑 DialSessionOverPunchedUdp —— 与直连、中继**同一个**
  // session_tls（pin/版本/防重放一字不改）。
  //
  // 为什么放在"拨号之前"：用户现场的 894ms 里，中继那一跳是物理成本；打洞成功就是省掉
  // 它。而失败的回调必须把原因打成 `p2p_path=udp_failed …` 一行，然后这里**接着拨**——
  // 打洞失败不等于这次会话失败，只等于这次多花了几秒（没有对端时回调仍应快速返回
  // Timeout/NotFound/Busy）。
  //
  // facts 是这次会话自己的地址与 RTT（打洞阶段量的），由本层写进 `session_link=` 一行。
  // 回调不知道这些值时保持空白：日志写 unknown，不写 0.0.0.0 这种"看起来像地址"的假值。
  // 第一个参数是中止信号（NYCD-170）。主控端的竞速在壳里（Kotlin / CLI），这一层只消费
  // "一次打洞的结论"，所以调用点传 nullptr；签名与宿主侧保持一致，免得两份契约漂移。
  using UdpPunchSource = std::function<Status(const std::atomic<bool>* cancel,
                                              std::unique_ptr<transport::Socket>* out,
                                              std::string* reason, LinkFacts* facts)>;
  UdpPunchSource udp_punch;

  // 可选帧落地回调：解码帧有效后立即调用（在落盘/质量比较之前）。
  // 运行在会话线程，回调内不得阻塞；默认空，CLI 调用方行为完全不变。
  // 用途：Flutter 桌面壳把 NV12 帧 Present 到 FFI 持有的共享纹理。
  std::function<void(const media::DecodedFrame&)> on_decoded_frame;

  // ---- 摄像头（schema_rev 21）：被控端第二路流（stream_id = 1）----
  //
  // 摄像头的帧与桌面帧走**同一条**通道、同一个 PeerSession，靠 MediaHeader.stream_id 分流。
  // 客户端用**独立的**解码器实例：H.264 解码器的参考链是每路一份，混用一个实例会让两路
  // 互相顶掉参考帧（现象是两边同时花屏，而不是只坏一路）。
  bool request_camera{false};
  // CLI 判据（PR-2，NYCD-433）：会话开始即发 audio_start{source=Loopback}（听被控端
  // 扬声器），并统计收到的解码音频帧（audio_rx 行）。没有播放后端也计数——
  // 「synthetic loopback → wire → 解码」的端到端证据不依赖本机能不能出声。
  bool audio_loopback{false};
  std::string camera_id;  // 空 = 让被控端任选第一台
  std::uint16_t camera_width{640};
  std::uint16_t camera_height{480};
  std::uint16_t camera_fps{15};
  std::uint32_t camera_kbps{800};
  // 收满 N 帧摄像头帧后主动停流（0 = 不限）。CLI 验收靠它证明"画面真的出来了"。
  std::uint32_t camera_frames{0};
  // 第一帧摄像头画面落盘（BMP）。BMP 是唯一能被既有工具读的中间态，证明的不是
  // "收到字节"而是"解码出了像素"。
  std::string save_camera_frame;
  // 设备表与状态（denied/error 也走状态回调，UI 据此显示原因）。
  std::function<void(const protocol::CameraList&)> on_camera_list;
  std::function<void(const protocol::CameraState&)> on_camera_state;
  std::function<void(const media::DecodedFrame&)> on_camera_frame;

  // 运行时输入注入（可选，常驻会话由 FFI 挂载）：非空时 RunVideoClient 每拍把
  // 队列里的输入以裸 JSON session.input 发出。CLI/一次性会话留空，行为不变。
  std::shared_ptr<InputInjector> injector;

  // 多屏：目标屏选择（可选）。非空时 RunVideoClient 每拍检查一次，变更后发一条
  // session.start(display_id) 请被控端把采集目标换到那块屏。留空 = 不切屏，
  // 被控端按自己的配置采集（既有行为完全不变）。
  //
  // 输入那一路的 display_id 不在这里填：它由调用方（FFI/壳）按同一个值写进每条
  // session.input —— 两条通道共用同一个 id，是「看着哪块屏就点哪块屏」的前提。
  std::shared_ptr<DisplayTarget> display_target;

  // 摄像头运行时起停（主控端按钮驱动）。非空时：
  //   * 会话一开始就建好摄像头解码器（与 request_camera 同样的独立性要求），但**不**自动
  //     发 camera_start —— 起流是用户按按钮才发生的事；
  //   * 每一拍检查还有没有未发出的起/停请求，通道忙就下一拍重发。
  // 留空 = 老行为（request_camera 一次性起流，CLI/脚本一个字节都不变）。
  std::shared_ptr<CameraControl> camera_control;

  // 主控端音频（schema_rev 29，COL-255）：三件都由壳注入，语义见 session/audio_client.hpp。
  // 留空时 CLI/一次性会话逐字节不变。
  media::AudioPlaybackBackend* audio_playback{nullptr};
  std::shared_ptr<AudioControl> audio_control;
  std::shared_ptr<HostAudioControl> host_audio_control;
  // 隐私屏（schema_rev 12，v1.32）：主控端请求通道 + ack 回调。留空时 CLI/一次性会话
  // 行为逐字节不变。
  std::shared_ptr<PrivacyScreenClient> privacy_screen_control;
  std::function<void(const protocol::PrivacyScreenAck&)> on_privacy_screen_ack;
  // 锁屏远端（schema_rev 12/13/32，v1.33）：主控端请求通道 + ack/推送回调。留空时
  // CLI/一次性会话行为逐字节不变。
  std::shared_ptr<LockScreenClient> lock_screen_control;
  std::function<void(const protocol::LockScreenAck&)> on_lock_screen_ack;
  std::function<void(const protocol::LockState&)> on_lock_state;
  std::function<void(const protocol::LockShareState&)> on_lock_share_state;
  // 解锁服务（schema_rev 14，v1.35）：主控端请求通道 + 状态回调。留空时 CLI/一次性
  // 会话行为逐字节不变。
  std::shared_ptr<UnlockServiceClient> unlock_service_control;
  std::function<void(const protocol::UnlockServiceState&)> on_unlock_service_state;
  // 远程解锁（schema_rev 14，v1.36）：主控端请求通道 + ack 回调。留空时 CLI/一次性
  // 会话行为逐字节不变。口令只在内存里经过本层，任何日志都不打印它。
  std::shared_ptr<UnlockClient> unlock_control;
  std::function<void(const protocol::UnlockAck&)> on_unlock_ack;
  // 画面开关（schema_rev 36，NYCD-433 任务 B）：会话页「远程桌面」lane 的开关。
  // 留空时（CLI/一次性会话）行为逐字节不变 —— 画面跟着会话走，没有独立开关。
  std::shared_ptr<VideoEnableControl> video_enable_control;
  // 异步通知（运行在会话线程，回调内不得阻塞）：壳据此把状态推到 UI。
  // 与 camera 那两条同一条纪律：状态由 common 决定，壳只搬运。
  std::function<void(const protocol::AudioState&)> on_audio_state;
  std::function<void(const protocol::HostAudioState&)> on_host_audio_state;

  // 被控端注入统计（session.input_stats，Q1）。默认空，CLI 行为完全不变。
  //
  // 用途：桌面壳据此显示「注入被拒绝 N 次（对方窗口权限更高）」——UIPI 拦截是
  // 静默的，没有这条回调，用户只能看到「点了没反应」。
  // 与 on_decoded_frame 同一条纪律：运行在会话线程，回调内不得阻塞。
  std::function<void(const protocol::InputStats&)> on_input_stats;

  // 对端 START（schema_rev 7）：主控端从这里拿 cursor_baked —— 被控端采集是否把光标
  // 画进了帧。默认空，CLI 行为不变（CLI 不需要判断藏不藏光标）。
  // 运行在会话线程，回调内不得阻塞。
  std::function<void(const protocol::Start&)> on_session_start;

  // 输入往返延迟（schema_rev 7 / Q2）：被控端每 16 条回一条 input_ack，这里给出
  // 用**本端**发送时刻算出的往返毫秒数。默认空，CLI 行为不变。
  // 运行在会话线程，回调内不得阻塞。
  std::function<void(std::uint32_t)> on_input_rtt_ms;

  // ---- 文件互传（schema_rev 21）----
  // 非空：会话建立后把这份文件发给宿主（client → host），发完即退出（e2e/诊断口径）。
  std::string send_file;
  // 非空：接受宿主发来的文件并落到这个目录，接到第一份并校验成功即退出。
  // 空 = 不接受（默认拒绝，与宿主 --allow-file-transfer 同一哲学）。
  std::string recv_dir;
  std::uint64_t file_max_bytes{session::kFileMaxBytes};
  // 文件通道的发送限速（字节/秒；0 = 不限）。CLI 的 `--rate`。
  //
  // 为什么需要它：不限速时 8 MiB 在回环上不到 1 秒就传完，「暂停后字节数不涨」这条
  // 判据根本没有窗口去观察 —— 没有这个入口，那条验收项永远验不了。
  std::uint64_t file_rate_bps{0};
  // 诊断：发送到 N 字节时暂停 M 毫秒再继续（0 = 关）。
  //
  // 为什么做成 CLI 开关而不是只靠 UI：验收项「暂停时字节数不涨」需要一个**可自动复现**
  // 的触发点。没有它，这条判据只能靠人在手机上点，而人点的那一次永远不会进 CI。
  std::uint64_t file_pause_after_bytes{0};
  std::uint64_t file_pause_ms{0};

  // 会话真的建立起来了（通道已 Open，且配置了码时 SRP 已通过）。
  //
  // 为什么需要它（COL-77）：桌面壳原先只能看「会话线程启动了没有」+ 一段固定宽限期。
  // SRP 要等 10s 才判超时，宽限期远短于它，于是配对失败之后壳仍然显示「已连接」，
  // 失败只留在日志里。这个回调给壳一个**结果**而不是一个起点：只在成功路径触发一次。
  // 默认空，CLI 行为不变。运行在会话线程，回调内不得阻塞。
  std::function<void()> on_session_ready;

  // 对端证书的身份 SPKI（64 位小写 hex）。**成功与失败都报**。
  //
  // 为什么必须有它（NYCD-118）：会话 pin 是用户能填错的东西，而错的 pin 唯一的出路是
  // 把配置改成「对方实际是谁」。这句话只有握手内部拿得到——`DialTls` 失败时会销毁那条流，
  // 不在这里交出去，上层就只能报一句"连不上"，用户得自己想办法把指纹找出来。
  // 成功时该值也与实际校验过的身份一致（审计用）。
  // 默认空，CLI 行为不变。运行在会话线程（每次建链尝试后一次），回调内不得阻塞。
  std::function<void(std::string_view)> on_peer_pin;

  // 这次会话最终走了哪条路（直连 / 打洞 / 中继），在通道选定后报一次。
  //
  // 为什么要有它（NYCD-178）：桌面主控的「详情」必须能回答"这次是直连还是中继"，
  // 而这个结论只有建链那一层知道——壳自己按配置猜，会在"申请了中继但服务器没给票、
  // 回落直连"这类情形里写错。默认空，CLI 行为不变（它本来就把同一行打到 stdout）。
  // 运行在会话线程，回调内不得阻塞。
  std::function<void(LinkKind, const LinkFacts&)> on_link;

  // ---- 文件互传桥（schema_rev 21，常驻会话用）----
  // 非空：RunVideoClient 每拍泵一次它（发起/推进/取消/接收）。空 = 整条分支空跑，
  // CLI 与一次性会话的行为逐字节不变 —— 这是本轮最要紧的一条等价性。
  std::shared_ptr<FileTransferBridge> file_transfer;

  // 文件管理的请求桥（schema_rev 31）。非空：Attach 后每拍把 UI 排队的请求发出去。
  // 空 = 整条分支空跑，老客户端与 CLI 的行为逐字节不变。
  std::shared_ptr<FileManagerBridge> file_manager;

  // 剪贴板桥（schema_rev 34，NYCD-328 阶段二）。非空：Attach 后每拍推本端变化并执行
  // UI 排队的动作。空 = 整条分支空跑，CLI 与老客户端的行为逐字节不变。
  std::shared_ptr<ClipboardBridge> clipboard;

  // 桌面端录像（NYCD-499）：两路录制器（桌面 stream 0 / 摄像头 stream 1）在**解码前**
  // 旁路压缩帧，不重编码。非空时：主循环在 TakeFrame 循环里把 Annex-B 帧投给对应录制器，
  // 等关键帧期间按节拍发 keyframe_request(Recovery)，摄像头流停止/会话结束时收尾。
  // 留空时（CLI/一次性会话）逐字节不变：不解码前 tap、不发任何 keyframe_request。
  std::shared_ptr<RecordingControl> recording_control;

  // 会话中止信号（可空）。置位后 RunVideoClient 在主循环下一拍退出并走正常收尾
  // （发 Bye、关通道），RunClient 返回 Ok —— 常驻会话的 receive_sec 不限时，没有这个
  // 检查点，用户点「断开」后 worker 永远不返回，下一次连接恒报 ALREADY_RUNNING。
  // 只在主循环里查：拨号/握手阶段仍受各自的 timeout 约束（见 nycdesk_disconnect）。
  const std::atomic<bool>* cancel{nullptr};
};

// ---------------------------------------------------------------------------
// 文件互传桥：把 FileTransferSender/FileTransferReceiver 挂进**常驻**主控端会话。
//
// 为什么需要这一层：`RunFileClient` 是一次性模式（发完/收完即退出），而桌面壳要的是
// "会话开着的时候随手发一个文件"。两个状态机与通道解耦，只差"谁在会话循环里泵它们"。
//
// 线程模型（与 InputInjector / DisplayTarget 同一条纪律）：
//   * 会话线程：Attach / Pump / Shutdown，绝不在里面碰 UI；
//   * UI 线程：Request* 只入队（内部互斥），真正的网络动作全部发生在 Pump 里；
//   * 事件经 event_sink 回调（会话线程），调用方负责排队送到 UI（FFI 走帧回调同一条路）。
//
// 交互式接收：**默认拒绝**（与宿主 --allow-file-transfer 同一哲学）。收到的 offer 先挂起
// 并发一条 kIncoming 事件；用户接受时用他给的目录建接收端，拒绝则立刻回 file_reject ——
// 拒绝必须立刻打断对端，否则对方会把整个文件传完才收到"不要"。
class FileTransferBridge {
 public:
  enum class EventKind : std::uint8_t { kIncoming = 0, kProgress = 1, kResult = 2 };
  enum class Outcome : std::uint8_t {
    kNone = 0,
    kSent = 1,
    kReceived = 2,
    kFailed = 3,
    kDeclined = 4,
    kCancelled = 5
  };

  struct Event {
    EventKind kind{EventKind::kProgress};
    Outcome outcome{Outcome::kNone};
    std::uint32_t id{0};
    std::uint64_t total{0};
    std::uint64_t transferred{0};
    // 当前速率（字节/秒；0 = 未知或暂停）。只有独立文件通道会填它 —— 会话内文件族
    // 的进度回调只给字节数，界面按"没有速率"显示，不编一个出来。
    std::uint64_t rate_bps{0};
    // 这条任务当前是不是暂停态（界面据此把"暂停"按钮换成"继续"）。
    bool paused{false};
    // 这条事件来自**独立文件通道**（true）还是会话内文件族（false）。
    //
    // 为什么必须让上层知道：两条路径的完成日志必须能分开（`file_channel_recv_done` vs
    // `file_recv_done`），否则"文件通道到底有没有被用上"这个问题只能靠读代码回答 ——
    // 而 NYCD-328 的 E2E 正是这么假绿过一次：通道 ready 了，每一次传输却都走了会话通道。
    bool via_file_channel{false};
    bool outgoing{false};
    std::string name;
    std::string peer;
    std::string path;
    std::string detail;
    // 整文件 sha256（成功时有值）。CLI 的 `file_recv_done` 行一直带着它，E2E 靠它断言
    // "两端逐字节相等"；桥不把它带出来，那条断言就只能靠落盘文件自己算 —— 而"落盘对了"
    // 与"协议层校验通过了"是两件事（后者才是 file_done 的 ok 位）。
    std::string sha256_hex;
    // 续传起点（接收方向；0 = 从头）。E2E 的续传用例断言它 > 0。
    std::uint64_t resume_from{0};
  };

  static constexpr std::uint32_t kNoTransferId = 0;

  // 每拍给文件通道的时间上限。与 74 那边的"让路粒度"各自守一份：两边都靠对方
  // 就等于两边都没有上限。2 ms 对 30 fps（33 ms/帧）来说是零头，而 512 KB 窗口
  // 在千兆链路上约 4 ms —— 所以一拍发不完是常态，下一拍继续。
  static constexpr std::uint64_t kPumpBudgetUs = 2000;

  // 公告宽限：会话刚建立时 `session.file_channel` 还在路上，而用户（或 CLI 的
  // `--send-file`）往往就在这一刻点发送。不等的后果是"文件确实传过去了，但走的是
  // 画面那条链路" —— 功能看起来正常，而这条通道存在的理由被悄悄绕过。
  // NYCD-328 的 E2E 正是这么假绿过一次：`file_channel=ready` 打了 8 次、
  // `file_channel_recv_done` 0 次。
  //
  // 只对**第一次**发送生效：公告永远不来（老宿主、中继模式）时 1 秒后照常退回会话内
  // 文件族，之后的发送不再等 —— 否则每一次发送都要白等 1 秒。
  static constexpr std::uint64_t kFileChannelAnnounceGraceMs = 1000;

  // file_get 发出后等对端回 file_offer（或失败回包）的上限。对端要先算整文件 SHA-256
  // 才发 offer，大文件会慢；但「对端不支持 file_get」时它什么都不会回，没有这条超时
  // 界面就会永远转圈。
  static constexpr std::uint64_t kFileGetOfferTimeoutMs = 60000;

  explicit FileTransferBridge(std::string peer_label);
  ~FileTransferBridge();

  FileTransferBridge(const FileTransferBridge&) = delete;
  FileTransferBridge& operator=(const FileTransferBridge&) = delete;

  // 事件出口（会话线程调用）。加锁设置：可以在 Attach 之前或之后任一刻。
  void set_event_sink(std::function<void(const Event&)> sink);

  // 会话线程：接上 PeerSession 的六条消息与出站队列。重复调用忽略。
  void Attach(PeerSession& session, transport::Channel& channel, Clock& clock);

  // 会话线程：每拍一次。budget_us 是本拍的**时间上限**（文件永远不许把视频喂住）。
  void Pump(std::uint64_t budget_us);

  // 会话线程：会话结束时收尾（取消在途传输，对端立刻知道）。
  void Shutdown(std::string_view reason);

  // ---- UI 线程（只入队）----
  // 返回本次传输的 id（调用方拿它来对事件）；kNoTransferId = 参数非法。
  // id 在**入队时**就分配：Dart 侧要能立刻把"这条进度"对到"我点的那次发送"上。
  // target_dir 非空 = 上传到被控端指定目录（相对被控端允许的根）；name_override 非空 =
  // 覆盖 offer.name（冲突策略「重命名」用，仍然只允许基名）。
  std::uint32_t RequestSend(std::string path, std::string target_dir = std::string(),
                            std::string name_override = std::string());
  // 请求对端把远端文件推给本端（session.file_get）。返回请求 id；对端回 file_offer 时
  // 这条 offer 会绑定到同一个 id 上（调用方据此 accept 到用户选的本机目录）。
  std::uint32_t RequestGet(std::string path, std::uint64_t offset = 0);
  bool RequestAccept(std::uint32_t id, std::string directory);
  bool RequestReject(std::uint32_t id);
  bool RequestCancel(std::uint32_t id);

  // 诊断：当前是否有在途传输（测试与 UI 的"进行中"计数用）。
  bool busy() const;
  // 诊断：现在是不是"公告到了、正在等文件通道连上"（最多 5s）。
  // 一次性 CLI 循环用它决定要不要睡 1ms —— 这段等待里没有字节在动，
  // 不睡就是 5 秒的满核自旋。
  bool waiting_for_file_channel() const;

  // ---- 独立文件通道（schema_rev 33，NYCD-328）----
  //
  // 收到 session.file_channel 公告后，桥在**自己的线程**上拨那条连接（拨号会阻塞，
  // 绝不能放在会话线程上）。连上之后所有新传输都走它；连不上就继续用会话内文件族
  // —— 功能不消失，只是与画面共用一条链路。
  //
  // 工厂由 runner 提供：只有它知道宿主地址与 TLS pin（桥不该自己拼一份身份配置）。
  using FileChannelConfigFactory =
      std::function<bool(const protocol::FileChannel& announce, FileChannelClientConfig* out)>;
  void set_file_channel_factory(FileChannelConfigFactory factory);
  // 会话线程：收到公告。available=false 时保持会话内文件族（并记下原因）。
  void OnFileChannel(const protocol::FileChannel& announce);
  bool file_channel_active() const;
  // 暂停/继续：只有文件通道上的任务有这两个动作（会话内文件族没有暂停语义）。
  bool RequestPause(std::uint32_t id);
  bool RequestResume(std::uint32_t id);

  // 文件通道的发送限速（字节/秒；0 = 不限）。只作用于**独立文件通道**：会话内文件族
  // 没有这条入口，而它正是要被替换掉的那条路。
  // 用途有两个：产品上的「可选限速」，以及 E2E —— 不限速时 8 MiB 在回环上不到 1 秒
  // 就传完，「暂停后字节数不涨」这条判据根本没有窗口去观察。
  void set_rate_limit(std::uint64_t bytes_per_second);
  std::vector<FileTask> Tasks() const;

 private:
  struct PendingOffer {
    std::uint32_t id{0};
    protocol::FileOffer offer{};
  };
  enum class RequestKind : std::uint8_t { kSend, kAccept, kReject, kCancel, kGet };
  struct Request {
    RequestKind kind{RequestKind::kSend};
    std::uint32_t id{0};
    std::string text;
    std::string target_dir;
    std::string name;
    std::uint64_t offset{0};
  };

  void ApplyRequest(Request request);
  Event MakeResultEvent(Outcome outcome, std::uint32_t id, bool outgoing, std::string name = {},
                        std::uint64_t total = 0, std::string detail = {}) const;
  void WireReceiver();
  void Emit(Event event);
  void HandleOffer(const protocol::FileOffer& offer);
  void HandleGetFailure(const protocol::FileGet& failure);
  void EmitGetFailure(std::uint32_t id, const std::string& path, const std::string& detail);
  void StartFileChannel();
  void OnFileTask(const FileTask& task);
  void OnFileChannelResult(bool outgoing, const std::string& name, const std::string& path,
                           const std::string& detail, bool ok, const std::string& sha256_hex,
                           std::uint64_t resume_from);
  std::uint32_t IdFor(std::string_view transfer_id, bool create);
  std::string TransferIdFor(std::uint32_t id) const;
  void ReapFinished();

  std::string peer_label_;
  mutable std::mutex mutex_;
  std::function<void(const Event&)> event_sink_;
  std::deque<Request> requests_;
  std::uint32_t next_id_{1};

  PeerSession* session_{nullptr};
  transport::Channel* channel_{nullptr};
  Clock* clock_{nullptr};
  std::unique_ptr<transport::SendQueue> out_;
  std::unique_ptr<FileTransferSender> sender_;
  std::unique_ptr<FileTransferReceiver> receiver_;
  std::deque<PendingOffer> pending_offers_;
  std::map<std::uint32_t, std::string> id_to_transfer_;
  std::map<std::string, std::uint32_t> transfer_to_id_;
  std::uint32_t active_send_id_{kNoTransferId};
  std::uint32_t active_recv_id_{kNoTransferId};
  bool attached_{false};
  bool shutting_down_{false};
  // 文件通道：公告 → 起线程 → 连上之后接管新传输。
  FileChannelConfigFactory file_channel_factory_;
  protocol::FileChannel file_channel_announce_{};
  bool file_channel_announced_{false};
  // 公告宽限是否已经用掉（公告到了，或 1 秒过去了）。
  bool announce_grace_done_{false};
  // Attach 的时刻（毫秒）。宽限从这一刻算，不是从第一次发送算。
  std::uint64_t attached_ms_{0};
  bool file_channel_started_{false};
  std::unique_ptr<FileChannelClient> file_channel_;
  // 发送限速（0 = 不限）。连接还没起来时先记着，StartFileChannel 之后下发。
  std::uint64_t rate_limit_bps_{0};
  // 文件通道上"刚点发送、还不知道 transfer_id"的那一条：状态第一次到达时按名字绑定。
  std::uint32_t pending_send_id_{kNoTransferId};
  std::string pending_send_name_;
  // 等文件通道连上的起点（毫秒；0 = 没在等）。见 Pump 里的"先别落到会话通道上"。
  std::uint64_t file_channel_wait_ms_{0};
  // 已发出 file_get、还没等到 file_offer 的那一条（把 offer 认领成"我点的那份"）。
  std::uint32_t pending_get_id_{kNoTransferId};
  std::string pending_get_path_;
  std::uint64_t pending_get_deadline_ms_{0};
  // 用户在 offer 到达之前就取消了：offer 晚到时直接拒掉，不再弹给界面。
  bool pending_get_cancelled_{false};
};

// 返回 Ok = N 条全部按序收回；Timeout = 整轮超时；其余为致命错误。
Status RunClient(const ClientConfig& config);

// 等通道 Open（含身份类错误的短路）。视频接收与文件模式共用同一段等待逻辑：
// 各写一份的代价是"其中一条路径忘了拒绝 pin 不匹配"，而那种错会被退避重连洗成超时。
Status WaitForSessionOpen(transport::Channel& channel, Clock& clock, std::uint32_t timeout_ms);

// 文件互传模式（与回声/视频接收互斥）：--send-file 与/或 --recv-dir。
// channel 必须是已由 RunClient 建好（含 TLS/SRP）的那一条；本函数不拨号。
Status RunFileClient(const ClientConfig& config, transport::Channel& channel, Clock& clock);

// 文件互传事件的两条 CLI 路径（RunVideoClient 的桥 / RunFileClient）共用同一套日志口径：
// 事件名、`file_result` 行与 `file_offer` 行必须逐字节一致，否则 E2E 正则只对其中一条成立。
const char* FileTransferOutcomeName(FileTransferBridge::Outcome outcome) noexcept;
void PrintFileTransferResultLine(const FileTransferBridge::Event& event);
void HandleIncomingFileOffer(FileTransferBridge& bridge, const FileTransferBridge::Event& event,
                             const std::string& recv_dir);
std::uint32_t RequestSendFileAndLog(FileTransferBridge& bridge, const std::string& path);
void AttachFileTransferBridge(const std::shared_ptr<FileTransferBridge>& bridge,
                              PeerSession& session, transport::Channel& channel, Clock& clock,
                              const ClientConfig& config);

// 文件通道的拨号配置（RunVideoClient 与 RunFileClient **共用**）。
//
// 为什么必须抽出来：两处各写一份的代价是"pin / 端口填错的表现是文件通道连不上"，
// 而两份配置迟早分歧 —— 分歧之后一条路径能连、另一条连不上，排查方向完全错。
// 交互式接收（policy.enabled=false）也在这里定：offer 先挂起等用户决定，
// 自动拒绝会让对端在用户看到对话框之前就收到 denied。
FileTransferBridge::FileChannelConfigFactory MakeFileChannelFactory(
    transport::Endpoint endpoint, transport::SessionTlsConfig tls);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_CLIENT_RUNNER_HPP_
