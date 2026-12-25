// 独立文件通道（schema_rev 33，NYCD-328）：文件字节不再走画面/控制所在的那条连接。
//
// 为什么需要它（用户三条硬要求：不依靠远程画面的通道 / 双向 / 断链续传 / 实时状态）：
//   rev 21 把 file_offer/chunk/done 塞进会话通道，与视频、输入共用一条 TCP 和同一个发送
//   队列。传大文件时那条队列就是画面卡顿的来源；反过来画面重连会把一次传输打断在中间，
//   而"断在哪"只有接收端的 .part 知道。独立连接把两件事彻底解耦：文件通道断了不影响画面。
//   续传的当前口径：接收端保留 .part，同名文件再次 offer 时按 .part 实际长度续传；
//   **跨会话自动续传（file_resume / 任务日志）未实现**（NYCD-349 S-11；保留未实现、不排期），
//   任务表只活在当前连接，断链后随会话销毁；协议里的 session.file_resume 是保留消息，
//   本端不发送也不处理。
//
// 边界（与 rev 21 的两个状态机的关系）：
//   * 本层**不重写**窗口信用 / CRC / 整文件 sha256 —— 那些在 file_transfer.cpp 里，
//     这里只是把同一组 FileTransferSender / FileTransferReceiver 挂到**另一条** Channel 上。
//     两份实现必然分歧，而分歧的表现是"同一份文件在两条路径上校验结果不同"。
//   * 本层负责的是 rev 21 没有的三件事：一次性令牌、任务表（状态推送 + 并行上限）、
//     多任务并行（每连接上限 4）。
//
// 线程模型：
//   * FileChannelServer / FileChannelClient 各自持有一条**工作线程**：拨号/接受、收消息、
//     泵发送端、推状态都在那条线程上。会话线程只做两件事：下发令牌、投递"发这个文件"的请求。
//   * 请求队列与任务表由一把互斥锁保护；状态出口（status_sink）在**工作线程**上调用，
//     实现方必须自己排队送到 UI 线程（FFI 走既有事件回调，与帧回调同一条路）。
//
// 令牌口径（安全边界）：
//   * 32 字节 CSPRNG → 64 位 hex；一次性（消费即作废）、短时效（默认 30s）、绑定本次会话
//     （会话结束即 RevokeAll）。没有令牌的连接在第一条消息之后被断开，**碰不到任何路径
//     解析代码** —— 这是"新端口 = 新攻击面"的唯一缓解手段，配对码仍然是总门槛。
//   * 令牌只出现在会话通道（已认证）与文件通道的第一条消息里，不进日志。

#ifndef NYCDESK_SESSION_FILE_CHANNEL_HPP_
#define NYCDESK_SESSION_FILE_CHANNEL_HPP_

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/session/file_transfer.hpp"
#include "nycdesk/transport/channel.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/session_tls.hpp"
#include "nycdesk/transport/tls_provider.hpp"

namespace nycdesk {

namespace json {
class Value;
}  // namespace json

namespace session {

// 文件通道协议版本。与 schema_rev 无关：它只描述**这条连接上**的消息集，
// 老被控端不认识更高的值会回 FILE_CHANNEL_VERSION_UNSUPPORTED，主控端退回会话内文件族。
inline constexpr std::uint32_t kFileChannelVersion = 1;
// 默认端口：从会话端口 24800 之外单独取一个，避开 7812（中继/诊断常用）与 7813 的邻居。
inline constexpr std::uint16_t kDefaultFilePort = 7813;
// 每连接并行任务上限。4 是"用户同时拖几个文件"的常见上界，也是接收端池的大小：
// 再多就要开始排队，而排队会让"我点了发送却什么都没发生"变成常态。
inline constexpr std::uint8_t kFileChannelMaxTasks = 4;
// 令牌有效期。30s 覆盖"主控端先处理别的消息再连文件通道"的正常路径；
// 再长就失去"短时效"的意义（令牌一旦泄漏，可用的窗口就是它的寿命）。
inline constexpr std::uint32_t kFileChannelTokenTtlMs = 30000;
// 状态推送的最小间隔：进度每 250ms 一条，状态变化**立即**推。
// 为什么不是每条 chunk 都推：64 KB 一块在千兆链路上是 0.5ms 一块，逐块推会把状态消息
// 变成第二个数据流；而 250ms 对人眼已经是"实时"。
inline constexpr std::uint32_t kFileTaskStatusIntervalMs = 250;
// 任务表保留上限：长会话里对端不断发新 transfer_id 会让任务表与 UI 快照无限增长。
// 超过上限时按插入顺序淘汰最旧的终态任务（Done/Failed/Cancelled），在途任务永不淘汰。
inline constexpr std::size_t kFileChannelMaxRetainedTasks = 128;

// 一条传输任务在两端各自持有的状态。字段与 file_task_status 一一对应，
// 但**不是**同一条消息：任务表是本地的（只活在当前连接，断链后随会话销毁），
// 消息是推给对端的快照。
struct FileTask {
  std::string transfer_id;
  FileDirection direction{FileDirection::ClientToHost};
  std::string name;
  std::uint64_t total{0};
  std::uint64_t transferred{0};
  std::uint64_t rate_bps{0};
  protocol::FileTaskState state{protocol::FileTaskState::Pending};
  std::string error_code;
  // 本端在这条任务里的角色：true = 我在发，false = 我在收。界面据此决定"暂停"按钮
  // 是本地动作还是要把 file_task_control 发给对端。
  bool sending{false};
};

// 一次性令牌表。**不落盘**：令牌的寿命只有几十秒，落盘只会多一个泄漏面。
class FileChannelTokens {
 public:
  // 生成并登记一个令牌。返回空串 = CSPRNG 不可用（调用方必须如实降级，不许用弱随机）。
  std::string Issue(std::uint64_t now_ms, std::uint32_t ttl_ms);
  // 消费：存在 + 未过期 + 未被消费。成功即作废（一次性）。
  bool Consume(std::string_view token, std::uint64_t now_ms);
  void RevokeAll();
  std::size_t size() const;

 private:
  struct Entry {
    std::uint64_t expires_at_ms{0};
  };
  mutable std::mutex mutex_;
  std::map<std::string, Entry> entries_;
};

// 一条**已建立**的文件通道：两端共用（宿主在令牌校验通过之后、主控端在 ready 之后各建一个）。
//
// 为什么把"通道"与"谁在驱动它"分开：宿主用一条工作线程驱动，主控端也用一条工作线程驱动，
// 但两者的建链过程完全不同（accept+TLS vs dial+TLS+hello）。把驱动循环写在两处，
// 窗口信用/状态推送/续传的每一处改动都要改两遍 —— 那正是 rev 21 的 WireFileTransferHandlers
// 被抽出来的同一条理由。
class FileChannelSession {
 public:
  using StatusSink = std::function<void(const FileTask&)>;
  using ReceiveResultSink = std::function<void(const FileReceiveResult&)>;
  using SendResultSink = std::function<void(const FileSendResult&)>;
  // 交互式接收：policy.enabled=false 时收到的 offer 不自动拒绝，而是挂起并回调这里。
  using OfferSink = std::function<void(const protocol::FileOffer&)>;

  FileChannelSession(transport::Channel& channel, Clock& clock, FileReceivePolicy policy,
                     std::uint8_t max_tasks, std::uint64_t max_bytes);
  ~FileChannelSession();

  FileChannelSession(const FileChannelSession&) = delete;
  FileChannelSession& operator=(const FileChannelSession&) = delete;

  void set_target_resolver(FileTransferReceiver::TargetResolver resolver);
  void set_status_sink(StatusSink sink) { status_sink_ = std::move(sink); }
  void set_receive_result_sink(ReceiveResultSink sink) { receive_result_sink_ = std::move(sink); }
  void set_send_result_sink(SendResultSink sink) { send_result_sink_ = std::move(sink); }
  void set_offer_sink(OfferSink sink) { offer_sink_ = std::move(sink); }
  // 发送限速（字节/秒；0 = 不限）。对**之后**创建的发送槽生效，已在途的槽也一并改 ——
  // 用户中途改限速时不该只影响下一条任务。设计文档里的「可选限速」。
  void set_rate_limit(std::uint64_t bytes_per_second);

  // 交互式接收的两个决定。返回 false = 没有这条挂起的 offer（用户点晚了/对端已取消）。
  bool AcceptOffer(std::string_view transfer_id, const std::string& directory);
  bool RejectOffer(std::string_view transfer_id, protocol::FileRejectReason reason);

  // 发起一次发送。返回 Busy = 并行任务已满（调用方应当告诉用户"等一条传完"）。
  // remote_dir / offer_name 语义见 FileTransferSender::Offer（上传落点与冲突重命名）。
  Status Offer(const std::string& path, FileDirection direction, std::uint64_t resume_from = 0,
               const std::string& remote_dir = std::string(),
               const std::string& offer_name = std::string());
  // 按任务 ID 取消/暂停/继续。返回 false = 没有这条任务（或它已经结束）。
  bool Cancel(std::string_view transfer_id, std::string_view reason);
  bool Pause(std::string_view transfer_id);
  bool Resume(std::string_view transfer_id);

  // 收一条已解码的消息（由驱动方从 Channel 取出后交进来）。
  // text 是原始 JSON（解码器只接受文本），root 是同一份文本的解析结果（判别用）。
  void OnMessage(std::string_view text, const json::Value& root);
  // 每拍：推进发送端 + 推状态。驱动方在收完消息之后调用一次。
  void Pump();
  // 通道断开/会话结束：取消在途任务（对端立刻知道），清空任务表。
  void Shutdown(std::string_view reason);

  std::vector<FileTask> Tasks() const;
  bool Active() const;
  // 解码失败被丢掉的帧数（限速日志只压输出，计数始终如实累加）。
  std::uint64_t dropped_messages() const noexcept { return dropped_messages_; }
  // 记一条解码/语法失败并限速打日志（只列键名，不打值）。
  void LogDropped(const char* kind, const json::Value& root);

 private:
  struct SenderSlot {
    std::unique_ptr<FileTransferSender> sender;
    std::string transfer_id;
    std::string path;
    std::vector<std::uint8_t> sha256;
    std::uint64_t size{0};
    std::uint64_t last_sent{0};
    std::uint64_t last_sample_ms{0};
    bool paused{false};
    bool finished{false};
  };

  void HandleOffer(const protocol::FileOffer& offer);
  void HandleTaskControl(const protocol::FileTaskControl& control);
  void HandleTaskStatus(const protocol::FileTaskStatus& status);
  void HandleAccept(const protocol::FileAccept& accept);
  void HandleReject(const protocol::FileReject& reject);
  void HandleCancel(const protocol::FileCancel& cancel);
  void HandleChunk(const protocol::FileChunk& chunk);
  void HandleDone(const protocol::FileDone& done);

  FileTask* FindTask(std::string_view transfer_id);
  const FileTask* FindTask(std::string_view transfer_id) const;
  FileTask& UpsertTask(std::string_view transfer_id);
  FileTask& InitOfferTask(const protocol::FileOffer& offer);
  void Publish(const FileTask& task, bool force);
  void SendTaskControl(std::string_view transfer_id, protocol::FileTaskAction action);
  void PruneTasks();
  void ReapFinished();
  std::size_t ActiveCount() const;
  FileTransferReceiver* IdleReceiver();
  bool ReceiverNameActive(const std::string& name) const;

  transport::Channel& channel_;
  Clock& clock_;
  FileReceivePolicy policy_;
  std::uint8_t max_tasks_{kFileChannelMaxTasks};
  // 发送限速（0 = 不限）。新槽创建时下发，改值时同步到在途的槽。
  std::uint64_t rate_limit_bps_{0};
  std::uint64_t max_bytes_{kFileMaxBytes};
  FileTransferReceiver::TargetResolver target_resolver_;

  std::vector<std::unique_ptr<FileTransferReceiver>> receivers_;
  std::vector<std::unique_ptr<SenderSlot>> senders_;
  std::map<std::string, FileTask> tasks_;
  std::deque<std::string> task_order_;
  std::map<std::string, std::uint64_t> last_publish_ms_;
  std::map<std::string, protocol::FileOffer> pending_offers_;

  StatusSink status_sink_;
  ReceiveResultSink receive_result_sink_;
  SendResultSink send_result_sink_;
  OfferSink offer_sink_;
  bool shutting_down_{false};
  std::uint64_t dropped_messages_{0};
  std::uint64_t drop_log_window_ms_{0};
  std::uint32_t drop_log_budget_{0};
  std::uint64_t drop_log_suppressed_{0};
};

// ---------------------------------------------------------------------------
// 宿主侧：监听 + 令牌 + 一条工作线程。
// ---------------------------------------------------------------------------

struct FileChannelServerConfig {
  std::string bind_addr{"0.0.0.0"};
  std::uint16_t port{kDefaultFilePort};
  // 与会话通道**同一个**服务端身份：文件通道也是 TLS，pin 与证书必须一致，
  // 否则主控端要么拒绝连接、要么得为第二条连接再配一次 pin（用户不可能知道该填哪个）。
  transport::TlsServerIdentity* tls_identity{nullptr};
  std::uint32_t handshake_ms{5000};
  std::uint32_t token_ttl_ms{kFileChannelTokenTtlMs};
  std::uint8_t max_tasks{kFileChannelMaxTasks};
  std::uint64_t max_bytes{kFileMaxBytes};
};

class FileChannelServer {
 public:
  FileChannelServer();
  ~FileChannelServer();

  FileChannelServer(const FileChannelServer&) = delete;
  FileChannelServer& operator=(const FileChannelServer&) = delete;

  // 开监听并起工作线程。失败时返回具体状态（调用方据此发 available=false 并说明原因）。
  Status Open(const FileChannelServerConfig& config);
  void Close();
  bool open() const { return open_; }
  // 实际绑定的端口（config.port = 0 时由内核分配）。
  std::uint16_t port() const { return bound_port_; }

  // 会话线程：认证通过后调用，返回一次性令牌。空串 = 文件通道不可用（未 Open 或 CSPRNG 失败）。
  std::string BeginSession(FileReceivePolicy policy, FileTransferReceiver::TargetResolver resolver);
  // 会话线程：会话结束（令牌立即作废、在途任务取消）。
  void EndSession();

  // 会话线程：请求把远端文件发给主控端（file_get 的落点）。返回 false = 文件通道没连上，
  // 调用方应当退回会话内文件族（rev 21 的 file_sender），而不是让用户看到"没反应"。
  bool RequestSend(const std::string& path, std::uint64_t resume_from);
  bool Cancel(std::string_view transfer_id);
  bool Pause(std::string_view transfer_id);
  bool Resume(std::string_view transfer_id);
  bool connected() const;

  void set_status_sink(FileChannelSession::StatusSink sink);
  void set_receive_result_sink(FileChannelSession::ReceiveResultSink sink);
  void set_send_result_sink(FileChannelSession::SendResultSink sink);
  std::vector<FileTask> Tasks() const;

 private:
  struct Request {
    enum class Kind : std::uint8_t { kSend, kCancel, kPause, kResume };
    Kind kind{Kind::kSend};
    std::string text;
    std::uint64_t offset{0};
  };

  void Run();
  bool AcceptConnection(std::uint32_t poll_ms);
  void ResetSessionLocked();
  void EnqueueRequest(Request::Kind kind, std::string text, std::uint64_t offset = 0);
  void DrainRequests(FileChannelSession& session);
  void PublishStatus(const FileTask& task);
  void ReleaseActiveConnection();

  FileChannelServerConfig config_{};
  transport::Listener* listener_{nullptr};
  std::uint16_t bound_port_{0};
  bool open_{false};
  std::atomic<bool> running_{false};
  std::thread thread_;

  mutable std::mutex mutex_;
  FileChannelTokens tokens_;
  std::deque<Request> requests_;
  std::atomic<bool> session_armed_{false};
  std::atomic<std::uint64_t> session_generation_{0};
  bool active_connection_{false};
  std::condition_variable state_cv_;
  FileReceivePolicy policy_{};
  FileTransferReceiver::TargetResolver resolver_;
  FileChannelSession::StatusSink status_sink_;
  FileChannelSession::ReceiveResultSink receive_result_sink_;
  FileChannelSession::SendResultSink send_result_sink_;
  std::atomic<bool> connected_{false};
  std::vector<FileTask> last_tasks_;
};

// ---------------------------------------------------------------------------
// 主控端：拨号 + hello + 一条工作线程。
// ---------------------------------------------------------------------------

struct FileChannelClientConfig {
  std::string host;
  std::uint16_t port{0};
  transport::SessionTlsConfig tls{};
  std::string token;
  std::uint32_t connect_timeout_ms{5000};
  FileReceivePolicy policy{};
  std::uint8_t max_tasks{kFileChannelMaxTasks};
  std::uint64_t max_bytes{kFileMaxBytes};
};

class FileChannelClient {
 public:
  FileChannelClient();
  ~FileChannelClient();

  FileChannelClient(const FileChannelClient&) = delete;
  FileChannelClient& operator=(const FileChannelClient&) = delete;

  // 起工作线程：拨号 → TLS → hello → 等 ready。失败时线程退出，failed() 为 true，
  // 原因在 error()（人类可读，不含令牌）。
  Status Start(const FileChannelClientConfig& config);
  void Stop();
  bool connected() const { return connected_.load(); }
  bool failed() const { return failed_.load(); }
  std::string error() const;

  Status Offer(const std::string& path, std::uint64_t resume_from = 0,
               const std::string& target_dir = std::string(),
               const std::string& name_override = std::string());
  bool Cancel(std::string_view transfer_id);
  bool Pause(std::string_view transfer_id);
  bool Resume(std::string_view transfer_id);
  // 发送限速（字节/秒；0 = 不限）。工作线程起来之前调用也生效：值先记着，
  // 会话建好之后下发（见 Run）。
  void set_rate_limit(std::uint64_t bytes_per_second);
  // 交互式接收：policy.enabled=false 时收到的 offer 挂起，等这两个决定。
  bool AcceptOffer(std::string_view transfer_id, const std::string& directory);
  bool RejectOffer(std::string_view transfer_id);

  void set_status_sink(FileChannelSession::StatusSink sink);
  void set_receive_result_sink(FileChannelSession::ReceiveResultSink sink);
  void set_send_result_sink(FileChannelSession::SendResultSink sink);
  void set_offer_sink(FileChannelSession::OfferSink sink);
  std::vector<FileTask> Tasks() const;

 private:
  struct Request {
    enum class Kind : std::uint8_t { kSend, kCancel, kPause, kResume, kAccept, kReject };
    Kind kind{Kind::kSend};
    std::string text;
    std::string directory;
    std::string target_dir;
    std::string name;
    std::uint64_t offset{0};
  };

  void Run();
  void EnqueueRequest(Request::Kind kind, std::string text, std::uint64_t offset = 0,
                      std::string directory = {}, std::string target_dir = {},
                      std::string name = {});
  void DrainRequests(FileChannelSession& session);
  void PublishStatus(const FileTask& task);

  FileChannelClientConfig config_{};
  std::atomic<bool> running_{false};
  std::atomic<bool> connected_{false};
  std::atomic<bool> failed_{false};
  std::thread thread_;

  mutable std::mutex mutex_;
  std::deque<Request> requests_;
  std::string error_;
  FileChannelSession::StatusSink status_sink_;
  FileChannelSession::ReceiveResultSink receive_result_sink_;
  FileChannelSession::SendResultSink send_result_sink_;
  FileChannelSession::OfferSink offer_sink_;
  std::vector<FileTask> last_tasks_;
  // 发送限速（0 = 不限）。Start 之前设也生效：Run 建好会话后下发。
  std::uint64_t rate_limit_bps_{0};
};

// 令牌生成（32 字节 CSPRNG → 64 位小写 hex）。空串 = CSPRNG 不可用。
std::string NewFileChannelToken();

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_FILE_CHANNEL_HPP_
