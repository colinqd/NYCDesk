// 主控端的剪贴板桥（schema_rev 34，NYCD-328 阶段二）。
//
// 为什么需要一层桥而不是让 UI 直接拿 ClipboardChannel：
//   ClipboardChannel 是**非线程安全**的（它在会话线程上被 Poll/OnGet/OnData 驱动），
//   而 UI（Dart 经 FFI）在另一条线程上点"粘贴到本机"。两者直接共享一个对象就是一处
//   数据竞争，而它的表现是"偶尔贴进去半张图"——最难复现的一类。
//   桥的做法与 FileManagerBridge / FileTransferBridge 完全一致：UI 只入队，会话线程在
//   Pump 里出队执行；状态快照由一把互斥锁保护。
//
// 为什么"拉内容"与"写剪贴板"是两个动作而不是一个：
//   延迟渲染的意义就是**用户先看到有什么、再决定要不要**。合成一个动作之后，点一下
//   就等于"把对端剪贴板覆盖到本机"，而用户可能只是想看看那是什么。
//   两个动作也对应两条不同的失败路径：拉失败（对端剪贴板变了）与写失败（本机剪贴板
//   被占用），界面要说的不是同一句话。

#ifndef NYCDESK_SESSION_CLIPBOARD_BRIDGE_HPP_
#define NYCDESK_SESSION_CLIPBOARD_BRIDGE_HPP_

#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/session/clipboard_channel.hpp"
#include "nycdesk/session/peer_session.hpp"

namespace nycdesk {
namespace session {

class ClipboardBridge {
 public:
  // 给 FFI / UI 的一份快照。**不含内容**：界面只需要"有什么、多大、能不能贴"，
  // 把内容也放进来会让每次刷新都复制一份几 MB 的图片。
  struct Snapshot {
    // 本端剪贴板后端可用（Linux 本版为 false）。
    bool local_available{false};
    // 对端有没有通知过（false = 对端没开剪贴板，或还没复制过东西）。
    bool has_remote{false};
    std::uint32_t remote_seq{0};
    // 位掩码，见 FormatBit()。
    std::uint32_t remote_formats{0};
    std::string remote_hint;  // "文本 1.2 KB" / "图片 1920×1080" / "3 个文件"
    bool remote_sensitive{false};
    // 正在收的那一份的进度（0/0 = 没有在收）。
    std::uint32_t assembling_total{0};
    std::uint32_t assembling_received{0};
    // 最近一次动作的结果（人类可读，**不含内容**）。空 = 还没做过动作。
    std::string detail;
    // 最近一次成功写进本机剪贴板的版本号（0 = 还没写过）。
    std::uint32_t applied_seq{0};
    // 最近一次拉到的内容是否已经在手上（true = 可以 RequestApply）。
    bool pending_ready{false};
  };

  explicit ClipboardBridge(std::string peer_label);
  ~ClipboardBridge();

  ClipboardBridge(const ClipboardBridge&) = delete;
  ClipboardBridge& operator=(const ClipboardBridge&) = delete;

  // 状态变化出口（会话线程调用）。只在**快照真的变了**时触发：FFI 拿它发一条
  // CLIPBOARD_STATE 事件，界面据此刷新"远端剪贴板：文本 1.2 KB"。
  // 不逐拍触发：宿主/主控端的会话循环一拍可能只有几毫秒，逐拍发事件会把 Dart 的
  // 事件队列灌满，而剪贴板状态一秒变不了几次。
  using StateSink = std::function<void(const Snapshot&)>;
  void set_state_sink(StateSink sink) { state_sink_ = std::move(sink); }

  // 后端由壳注入（空 = 本平台没有剪贴板实现）。必须在 Attach 之前调用。
  void set_backend(ClipboardBackend* backend) { backend_ = backend; }
  void set_path_mapper(ClipboardChannel::PathMapper mapper) { path_mapper_ = std::move(mapper); }

  // 会话线程：接上 PeerSession 的三条剪贴板消息。
  void Attach(PeerSession& session, Clock& clock);
  // 会话线程：每拍一次（推本端变化 + 执行排队的 UI 请求）。
  void Pump();
  // 会话线程：会话结束（清空队列与在收的半份内容）。
  void Shutdown(std::string_view reason);

  // ---- UI 线程（只入队）----
  // 拉对端某一版的内容。返回 false = 对端还没通知过（没有可要的版本）。
  bool RequestFetch(protocol::ClipboardFormat format);
  // 把本端剪贴板推给对端（发一条 clipboard 通知）。
  bool RequestPush();
  // 把最近一次拉到的内容写进本机剪贴板。返回 false = 手上没有内容。
  bool RequestApply();

  Snapshot Get() const;

  // 位掩码的一位。Dart 侧按位判"能不能要文本/图片/文件"。
  static std::uint32_t FormatBit(protocol::ClipboardFormat format);

 private:
  enum class RequestKind : std::uint8_t { kFetch, kPush, kApply };
  struct Request {
    RequestKind kind{RequestKind::kFetch};
    protocol::ClipboardFormat format{protocol::ClipboardFormat::Text};
  };

  void ApplyRequest(const Request& request);
  void SetDetail(std::string detail);
  // 快照与上一次发出去的那份比较。调用方必须已持有 mutex_；返回 true 表示变了，
  // *out 是那份拷贝。**不在这里调 sink** —— sink 里很自然会想再读一次快照
  // （`bridge->Get()`），而 Get() 要拿同一把 mutex_，在锁内回调就是自锁死。
  bool TakePublishLocked(Snapshot* out);
  // 锁外调用：把 TakePublishLocked 给出的那份交给 state_sink_。
  void Publish(const Snapshot& snapshot);

  std::string peer_label_;
  ClipboardBackend* backend_{nullptr};
  ClipboardChannel::PathMapper path_mapper_;

  mutable std::mutex mutex_;
  std::deque<Request> requests_;
  Snapshot snapshot_{};
  // 最近一次拉到的完整内容（RequestApply 用它）。只在会话线程上读写，但快照里的
  // pending_ready 要在锁内更新 —— 所以它跟着 mutex_ 一起保护。
  protocol::ClipboardData pending_{};
  bool pending_ready_{false};

  ClipboardChannel channel_;
  PeerSession* session_{nullptr};
  Clock* clock_{nullptr};
  bool shutdown_{false};
  StateSink state_sink_;
  // 上一次发出去的快照（只比"会变的那几个字段"，不比 detail 的措辞）。
  std::uint32_t published_seq_{0};
  bool published_pending_{false};
  std::uint32_t published_received_{0};
  std::string published_detail_;
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_CLIPBOARD_BRIDGE_HPP_
