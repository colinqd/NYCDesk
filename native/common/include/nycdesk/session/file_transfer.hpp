// 双向文件互传的核心（schema_rev 21 的六条会话消息）：发送端 / 接收端。
//
// 边界（与 transport 解耦）：
//   * 本文件不认识 TLS、socket、Channel：只通过 MessageSink 把**已编码的消息**以某个
//     优先级交给发送口。生产实现是 transport::SendQueue（分级队列 → Channel），
//     单测实现是一个把消息解回字段的收集器。这样"窗口/CRC/续传"这些纯逻辑不需要起网络。
//   * 落盘只做"临时文件 → 整文件校验 → 原子改名"这一条路；不执行、不打开任何收到的文件
//     （可执行文件、快捷方式、脚本都不碰）。这是安全边界，不是体验取舍。
//
// 线程模型：单线程（会话循环）。发送端由 Pump 驱动，接收端由 PeerSession 的消息回调驱动，
// 两者共用同一个 sink；sink 自身（SendQueue）也只在会话线程上使用。
//
// 窗口流控（没有独立 ack 消息时的口径）：
//   * file_accept 同时是"开始"与"信用更新"：resume_from = 接收端已写到的偏移，
//     window_bytes = 还能再收多少字节；
//   * 发送端只在 [credit_from, credit_from + window) 里发块，用完就等下一次 accept；
//   * 接收端每消费半个窗口重发一次 accept，于是 100 MB 的传输是 ~400 次信用更新，
//     每次 100 多字节，协议开销约 0.05%；
//   * **最后一条 accept 是"已校验并落盘"的确认**：接收端在 .part 通过 sha256 校验并
//     原子改名之后，回一条 resume_from = 文件大小、window_bytes = 0 的 file_accept。
//     正常信用更新的 window_bytes 永远 >= 1（策略里 0 会被补成默认窗口），所以「0 窗口」
//     只能是这一条确认。发送端收到它才算发送成功 —— 否则 file_done 之后直接报「已发送」，
//     会把"对端还没收全"（甚至"对端校验失败"）显示成成功。
//
// 断点续传（进程内）：
//   * 接收端把数据写进 `<目标名>.part`；同一文件的第二次 offer 会拿 .part 的大小当起点；
//   * 发送端只认 file_accept 里的 resume_from（它自己 offer 里那个只是请求）；
//   * 失败/取消删除 .part；进程被杀留下的 .part 会被下一次同名 offer 续上。

#ifndef NYCDESK_SESSION_FILE_TRANSFER_HPP_
#define NYCDESK_SESSION_FILE_TRANSFER_HPP_

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/transport/send_queue.hpp"

namespace nycdesk {
namespace session {

// 单块大小：64 KB。base64 后约 87 KB，加上 JSON 字段仍远低于 max_message_bytes(1 MiB)。
// 同时它也是"让路粒度"：发送队列每轮最多连发 8 块（512 KB）就必须给视频一次机会。
inline constexpr std::size_t kFileChunkBytes = 64u * 1024u;
// 块大小的下限与"每块占多少链路时间"的预算。
//
// 为什么块大小要跟着带宽变：慢链路上一个 64 KB 块本身就要 2.7 s（24 KB/s），输入排在
// 一个块后面就已经不可接受 —— 让路粒度是"一字节数"还是"一段时间"在这里是同一件事。
// 发送端按发送口给出的链路速率估计把块折成 50 ms 的字节数（clamp 到 [1 KiB, 64 KiB]）。
// 50 ms 与发送队列的 channel_queue_budget_ms 同源：两者加起来才是输入实际要等的上界。
inline constexpr std::size_t kFileMinChunkBytes = 1024u;
inline constexpr std::uint32_t kFileChunkBudgetMs = 50;
// 初始信用窗口：512 KB（= 8 块）。取 8 块的倍数是为了让一个窗口正好等于发送队列的一轮，
// 这样"窗口耗尽"与"让出一次"在同一拍发生，不会出现半轮悬空。
inline constexpr std::uint32_t kFileWindowBytes = 4u * 1024u * 1024u;
// 默认拒收上限：4 GiB。传大文件是产品目标，但"无上限"意味着一个远端 bug 能填满磁盘；
// 4 GiB 覆盖绝大多数单文件场景，需要的用户改配置即可。
inline constexpr std::uint64_t kFileMaxBytes = 4ull * 1024ull * 1024ull * 1024ull;
// 等「接收端校验并落盘」确认的上限。file_done 只是"我发完了"，主控端此刻还没有任何
// 证据说明对端收全了 —— 界面上的「已发送」必须等接收端把 .part 校验完、原子改名之后
// 的确认。超时即判失败：接收端崩了/磁盘慢到超出这一步的时间，用户看到的是失败而不是
// 一个假的绿勾。
inline constexpr std::uint32_t kFileVerifyTimeoutMs = 60000;
// Streaming 阶段等待对端信用/进度的上限。对端本机取消却因旧实现不发 file_cancel 时，
// 发送端填满窗口后会永远停在 Active；信号丢失时这条超时负责把会话收回到终态。
// 5 分钟是与 RunFileClient 总预算同量级的宽限：24 KB/s 链路上半个 4 MB 窗口就要 ~85s，
// 太短会把慢链路当成死链路（本仓库实测过用户 24 KB/s 的家庭 WiFi）。
inline constexpr std::uint32_t kFileStreamTimeoutMs = 300000;

enum class FileDirection : std::uint8_t {
  ClientToHost = 0,
  HostToClient = 1,
};

// wire 值与 session.start.active_direction / direction_hint 同一套小写名字。
const char* FileDirectionWireName(FileDirection direction) noexcept;
bool ParseFileDirection(std::string_view text, FileDirection* out) noexcept;

struct FileSendResult {
  bool ok{false};
  std::string name;
  std::uint64_t size{0};
  std::string sha256_hex;
  std::string error;  // 失败原因（人类可读；成功时为空）
};

struct FileReceiveResult {
  bool ok{false};
  // 结果归属的唯一键：同名文件并发时按名字找任务会错配（NYCD-349 S-13）。
  std::string transfer_id;
  std::string name;
  std::string path;  // 成功时的最终路径（重名时带 " (1)" 后缀）
  std::uint64_t size{0};
  std::uint64_t resume_from{0};
  std::string sha256_hex;
  std::string error;
};

struct FileSendStats {
  std::uint64_t chunks_sent{0};
  std::uint64_t bytes_sent{0};
  std::uint64_t sink_busy{0};      // 发送口满导致这一拍没发出去的次数
  std::uint64_t window_waits{0};   // 窗口耗尽等信用的次数
  // 信用轮数 = 收到多少条 file_accept。吞吐 / 轮数 = 每一轮（RTT）实际搬了多少字节，
  // 这是"RTT 受限还是带宽受限"的判据，不靠推理。
  std::uint64_t credit_rounds{0};
  // Pump 被调用多少次（= 会话循环跑多快）。它决定"每拍能不能塞满一个窗口"，
  // 是"发送端节拍受限还是带宽受限"的直接证据。
  std::uint64_t pumps{0};
  // 真正送出去东西的 Pump 次数：pumps 里窗口耗尽 / 发送口满的那些是无功而返的。
  // 与 credit_rounds 对照读：相等 = 一拍正好一轮信用；**小于** = 一拍连续打满了几轮信用
  // （抓满窗口），大于 = 一拍被背压打断、同一个窗口分了几拍才走完。
  std::uint64_t send_rounds{0};
  // Pump 里真正花在"读盘 + 编码 + 入队"上的时间。它与总时长之比回答"发送端是不是瓶颈"。
  std::uint64_t busy_us{0};
};

struct FileRecvStats {
  std::uint64_t offers{0};
  std::uint64_t accepted{0};
  std::uint64_t rejected{0};
  std::uint64_t chunks{0};
  std::uint64_t bytes{0};
  std::uint64_t crc_errors{0};
  std::uint64_t offset_errors{0};
  std::uint64_t sha_errors{0};
  std::uint64_t written_errors{0};
  std::uint64_t resumed{0};
  // 落盘与收尾校验各自花的时间。分开记的理由：磁盘慢（含杀毒实时扫描）与整文件
  // 复算 sha256 是两个完全不同的瓶颈，混在一起就分不出该治哪一个。
  std::uint64_t write_us{0};
  std::uint64_t verify_us{0};
  // 发出去多少条 file_accept（信用窗口的节拍）。
  std::uint64_t accepts_sent{0};
  // 相邻两块之间的间隔总和/最大值：接收端"一块一块来"还是"一次来一批"，
  // 看平均间隔与发送端每拍块数的比值就够了。
};

// 接收策略：宿主默认拒绝（enabled=false），必须显式 --allow-file-transfer 才打开。
// directory 为空 = 这台机器上没有可用的下载目录 → 回 unsupported，绝不写到当前目录。
struct FileReceivePolicy {
  bool enabled{false};
  std::string directory;
  std::uint64_t max_bytes{kFileMaxBytes};
  std::uint32_t window_bytes{kFileWindowBytes};
};

// 临时文件的落盘后端。抽成接口只为一件事：**磁盘满必须能在单测里真的发生**，
// 而不是靠"把真磁盘填满"。生产实现是 std::FILE（MakeDiskPartFileSink）。
class PartFileSink {
 public:
  virtual ~PartFileSink() = default;
  // 打开/创建 path。已存在时**保留内容**，*size 回填打开那一刻的已有字节数。
  //
  // 这是续传起点唯一的来源，契约有两条，违反任何一条都会丢用户数据：
  //   1. 已存在的内容一个字节也不许截掉。*size == 0 只能表示"这个文件确实是空的"，
  //      不能表示"我没能问出它有多大"。
  //   2. 失败原因必须分档：NotFound（名字确实不存在且创建失败）/ AccessDenied（没权限）/
  //      Busy（被别的进程占用，稍后重试可能成功）/ IoError（其余）。
  //      **绝不允许**把后三档折叠成 Ok（= 0 字节）——那样调用方会从头重下，并把已有的
  //      进度覆盖掉（NYCD-86：fs::exists 在两条 STL 上都不报错，旧实现正是这么折叠的）。
  virtual Status Open(const std::string& path, std::uint64_t* size) = 0;
  virtual Status Write(ByteSpan data) = 0;
  virtual void Close() = 0;
  virtual void Remove(const std::string& path) = 0;
};

std::unique_ptr<PartFileSink> MakeDiskPartFileSink();

// 文件名安检：只接受"基名"。路径成分、控制字符、Windows 设备名（CON/NUL/COM1…）一律拒绝。
// 返回 false = 这次 offer 必须被拒（denied），而不是截断/改写——静默改写会把
// "对端想写别人家目录"变成"我们帮他挑了个名字"，日志里再也看不出攻击尝试。
bool IsSafeFileName(std::string_view name);

// 重名后缀（`report.pdf` → `report (1).pdf` → … → 带 transfer_id 的兜底名）与
// 「目标已存在就换下一个」的落盘动作，在 file_transfer.cpp 内部一次完成。
//
// 为什么不再对外暴露"算一个唯一路径"的函数：路径算出来到真正改名之间有窗口，
// 用户在这个窗口里存一个同名文件就会被静默覆盖（实测输出见 NYCD-86 报告）。
// 名字是否被占用只能由改名本身回答（见 platform/file_ops.hpp 的 MoveFileNoReplace）。

class FileTransferSender {
 public:
  using ResultHandler = std::function<void(const FileSendResult&)>;
  using ProgressHandler = std::function<void(std::uint64_t sent, std::uint64_t total)>;

  FileTransferSender(transport::MessageSink& sink, Clock& clock);
  ~FileTransferSender();

  FileTransferSender(const FileTransferSender&) = delete;
  FileTransferSender& operator=(const FileTransferSender&) = delete;

  // 打开文件、算整文件 SHA-256、发 file_offer。此时还不知道接收端认不认，状态是 Offering。
  //
  // resume_from 是**发送端请求**的起点（schema_rev 30 起 file_get 会把它带进来：接收端
  // 已经有的 .part 字节数）。真正的起点仍由接收端的 file_accept 决定 —— 这里只是把它
  // 说出来，免得对端要猜我们打算从哪开始。
  //
  // target_dir（schema_rev 30）：上传要落到的远端目录（相对被控端允许的根；空 = 接收端
  // 默认目录）。name_override 非空时覆盖 offer.name（冲突策略「重命名」用）；它仍然只
  // 允许基名，非法名字在发 offer 之前就拒绝，而不是让对端回一条拒绝。
  Status Offer(const std::string& path, FileDirection direction, std::uint64_t resume_from = 0,
               const std::string& target_dir = std::string(),
               const std::string& name_override = std::string());
  // 恢复发送时重置 Streaming 超时：暂停期间不 Pump，旧截止时刻会把恢复误判成超时。
  void ResetStreamTimeout();

  // 一次传输结束（Completed/Failed/Cancelled）后回到 Idle，允许同一个发送器发起下一次。
  // 会话内文件族只有一个发送器（桥在 Attach 时建一次），不重置的话第二次发送会以
  // InvalidArgument 失败；独立文件通道每个任务新建发送器，不受影响。
  void Reset();

  // 对端消息入口（由 PeerSession 回调转发；transfer_id 不符的消息一律忽略）。
  void OnAccept(const protocol::FileAccept& accept);
  void OnReject(const protocol::FileReject& reject);
  void OnCancel(const protocol::FileCancel& cancel);

  // 本端取消：发 file_cancel、关文件、回调 Result(ok=false)。
  void Cancel(std::string_view reason);

  // 按窗口把块读出来、编码、入队。每拍调用一次（会话循环）。
  Status Pump();

  bool active() const noexcept;
  bool completed() const noexcept { return state_ == State::Completed; }
  bool failed() const noexcept { return state_ == State::Failed || state_ == State::Cancelled; }
  const std::string& transfer_id() const noexcept { return transfer_id_; }
  const std::string& name() const noexcept { return name_; }
  // 打开文件时量到的字节数（Offer 成功之后才有意义）。任务表要拿它显示总量：
  // 没有它，界面在第一条进度回调之前只能显示"0 / 0"。
  std::uint64_t size() const noexcept { return size_; }
  const FileSendStats& stats() const noexcept { return stats_; }
  void set_result_handler(ResultHandler handler) { result_handler_ = std::move(handler); }
  void set_progress_handler(ProgressHandler handler) { progress_handler_ = std::move(handler); }

  // 发送限速（字节/秒；0 = 不限）。设计文档里的「可选限速」，同时是 E2E 的观测入口：
  // 不限速时 8 MiB 在回环上不到 1 秒就传完，「暂停后字节数不涨」这条判据根本没有窗口
  // 去观察。令牌桶按**实际发出去的字节**扣，不是按拍数扣 —— 按拍数扣的话块大小一变
  // 速率就跟着变，而块大小本身是按链路速率估出来的。
  void set_rate_limit(std::uint64_t bytes_per_second);

 private:
  enum class State : std::uint8_t {
    Idle,
    Offering,
    Streaming,
    // file_done 已发出，等接收端"校验并落盘"的确认（见头文件窗口流控最后一条）。
    AwaitVerify,
    Completed,
    Failed,
    Cancelled
  };

  void Finish(bool ok, std::string error);
  Status SendChunk();
  // 令牌桶：够发 want 字节才放行。只检查不扣，扣在 SendChunk 真正发出去之后。
  bool RateAllows(std::size_t want);
  // 这一块切多大：由发送口的链路速率估计折算（见 kFileChunkBudgetMs）。
  std::size_t ChunkBytes() const;
  bool WindowOpen() const;

  transport::MessageSink& sink_;
  Clock& clock_;
  State state_{State::Idle};
  std::string transfer_id_;
  std::string path_;
  std::string name_;
  std::uint64_t size_{0};
  std::string sha256_hex_;
  std::vector<std::uint8_t> sha256_bytes_;
  std::ifstream file_;
  // 文件读取位置（绝对偏移）。只增不减：accept 可能把起点前移（续传），但永不回退。
  std::uint64_t next_offset_{0};
  // AwaitVerify 的截止时刻（毫秒，来自注入的 Clock）。
  std::uint64_t verify_deadline_ms_{0};
  // Streaming 阶段等待信用/进度的截止时刻（毫秒；0 = 还没进入 Streaming）。
  std::uint64_t stream_deadline_ms_{0};
  std::uint64_t credit_from_{0};
  std::uint64_t credit_window_{0};
  // 限速令牌桶（见 set_rate_limit）。0 = 不限，此时三个字段都不参与判断。
  std::uint64_t rate_limit_bps_{0};
  std::uint64_t rate_tokens_{0};
  std::uint64_t rate_last_ms_{0};
  // 上一拍是不是被限速挡住（Pump 据此把 Busy 归到限速而不是发送口满）。
  bool rate_blocked_{false};
  FileSendStats stats_{};
  ResultHandler result_handler_;
  ProgressHandler progress_handler_;
};

class FileTransferReceiver {
 public:
  using ResultHandler = std::function<void(const FileReceiveResult&)>;
  using ProgressHandler = std::function<void(std::uint64_t received, std::uint64_t total)>;

  // part_sink 为空时用磁盘实现；单测注入假实现来模拟磁盘满。
  FileTransferReceiver(transport::MessageSink& sink, Clock& clock, FileReceivePolicy policy,
                       std::unique_ptr<PartFileSink> part_sink = nullptr);
  ~FileTransferReceiver();

  FileTransferReceiver(const FileTransferReceiver&) = delete;
  FileTransferReceiver& operator=(const FileTransferReceiver&) = delete;

  void OnOffer(const protocol::FileOffer& offer);
  void OnChunk(const protocol::FileChunk& chunk);
  void OnDone(const protocol::FileDone& done);
  void OnCancel(const protocol::FileCancel& cancel);

  // 本端用户取消：先向对端发 file_cancel 再清理 .part 并回结果。
  // 不能复用 OnCancel —— 那是「对端取消」的入口，只清本端，发送端会永远等不到信用。
  void CancelLocal(std::string_view reason);

  // 接收侧暂停/继续：暂停时停止发新的信用窗口（对端窗口耗尽后自然停下），继续时
  // 立刻补一条 accept 把窗口重新打开。对端发送端同时会收到 file_task_control。
  void Pause();
  void Resume();

  // 放弃一次接收但**保留 .part**（链路断了，不是用户取消）。
  //
  // 为什么必须与 OnCancel 分开：OnCancel 的语义是"对端明确取消了"，两端都要删 .part；
  // 而链路断开（客户端进程被杀、网线拔了、文件通道被关）恰恰是**续传要救的那一种**。
  // 用 OnCancel 处理断链，等于把用户已经传了一半的 500 MB 删掉，然后下次从头再来 ——
  // 而"断链续传"是用户对这条通道的硬要求之一。
  void Abandon(std::string_view reason);

  // 上传落点解析（schema_rev 30）：target_dir 非空时由宿主把它翻译成绝对路径并证明在
  // 允许的根内（file_browse.cpp 的 ResolveUploadTarget）。返回 false 时 *reason 是要回的
  // file_reject 原因，*detail 给日志。为空 = 本端不接受 target_dir（回 Unsupported，
  // 不静默落到默认目录 —— 那会让"上传到 A 目录"的文件出现在 B）。
  using TargetResolver = std::function<bool(const std::string& target_dir, std::string* absolute,
                                            protocol::FileRejectReason* reason,
                                            std::string* detail)>;

  void set_target_resolver(TargetResolver resolver) { target_resolver_ = std::move(resolver); }

  // 交互式接收（独立文件通道用）：policy.enabled=false 时**不自动拒绝**，而是把 offer 挂起
  // 等调用方决定。桌面壳的语义是"先问用户"，而自动拒绝会让对端立刻收到 denied ——
  // 用户还没看到那个对话框，文件就已经被拒了。
  //
  // 为什么改策略而不是另建一个接收端：接收端的拒绝原因/日志/落盘路径都在同一个状态机里，
  // 另建一份必然出现"两条路径的拒绝文案不一样"。
  void set_policy(FileReceivePolicy policy) { policy_ = std::move(policy); }

  bool active() const noexcept { return state_ == State::Receiving; }
  bool paused() const noexcept { return paused_; }
  const std::string& transfer_id() const noexcept { return transfer_id_; }
  const std::string& name() const noexcept { return name_; }
  const FileRecvStats& stats() const noexcept { return stats_; }
  void set_result_handler(ResultHandler handler) { result_handler_ = std::move(handler); }
  void set_progress_handler(ProgressHandler handler) { progress_handler_ = std::move(handler); }

 private:
  enum class State : std::uint8_t { Idle, Receiving };

  void Reject(const protocol::FileOffer& offer, protocol::FileRejectReason reason,
              std::string_view detail);
  // .part 打不开 → 按 status 选拒绝原因（只有 Busy 表示可重试），具体状态进 detail。
  void RejectOpenFailure(const protocol::FileOffer& offer, Status status);
  void Abort(std::string_view reason);
  void SendCancel(std::string_view reason);
  void Complete(const protocol::FileDone& done);
  void SendAccept();
  void Deliver(FileReceiveResult result);

  transport::MessageSink& sink_;
  Clock& clock_;
  FileReceivePolicy policy_;
  std::unique_ptr<PartFileSink> part_sink_;
  TargetResolver target_resolver_;
  State state_{State::Idle};
  bool paused_{false};
  std::string transfer_id_;
  std::string name_;
  // 这次传输的落点（`target_dir` 解析后的绝对路径，或 policy_.directory）。
  // 必须与 part_path_ 同一个目录：落盘是「把 .part 改名到同一目录里的最终名」，
  // 两处各取一次来源就会把"上传到 A"的文件搬进 B（schema_rev 30 的默认下载目录）。
  std::string directory_;
  std::string part_path_;
  std::uint64_t size_{0};
  std::uint64_t expected_{0};
  std::uint64_t credit_from_{0};
  std::uint64_t resume_from_{0};
  std::string offer_sha256_hex_;
  FileRecvStats stats_{};
  ResultHandler result_handler_;
  ProgressHandler progress_handler_;
};

// 从文件流式算 SHA-256 与大小（发送端 offer、接收端 done 校验共用一份）。
Status HashFileSha256(const std::string& path, std::string* sha256_hex, std::uint64_t* size);

// ---------------------------------------------------------------------------
// 两个 runner（host 与 client）共用的接线与日志。
//
// 为什么放在这里而不是各 runner 里写一份：同一件事（"收到 offer 交给接收端"、
// "进度每 4 MB 一行"、"拒绝时打 file_reject name=... detail=..."）在两处各写一遍，
// 一旦有一处改了格式，e2e 的断言就会只覆盖到其中一侧。这也是本轮 dup 门禁盯的东西。
// ---------------------------------------------------------------------------

class PeerSession;

// 进度日志节流：每 4 MB（或首个非零进度）一行。*reported 由调用方持有（每方向一个）。
void LogFileProgress(const char* direction, std::uint64_t done, std::uint64_t* reported);

// prefix 让文件通道（独立连接）与会话内文件族打出可区分的行：`file_channel_recv_done`
// 与 `file_recv_done` 必须能分开，否则日志回答不了"这份文件走了哪条连接"。
void LogFileSendResult(const FileSendResult& result, std::string_view prefix = "file");
// 两个方向的结果打一行（宿主与客户端共用）：e2e 要能一眼看出"发出去多少 / 收下来多少"。
// 两边各写一份会被 dup 门禁按 40 token 窗口算成重复（实测 139 token），所以抽到这里。
void LogFileTransferSummary(bool send_ok, bool recv_ok, const struct FileSendStats& sent,
                            const struct FileRecvStats& received);
void LogFileReceiveResult(const FileReceiveResult& result, std::string_view prefix = "file");

// 六条消息的接线（offer/chunk/done → 接收端；accept/reject → 发送端；cancel → 两端）。
// 传 nullptr 的 handler 会在 PeerSession 里被忽略，所以调用方必须两个状态机都传进来。
void WireFileTransferHandlers(PeerSession& session, FileTransferSender& sender,
                              FileTransferReceiver& receiver);

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_FILE_TRANSFER_HPP_
