// 独立文件通道实现。口径与理由见头文件。
//
// 这一层刻意**不**重写窗口信用 / CRC / 整文件 sha256：那些在 file_transfer.cpp 里，
// 本文件只负责"把同一组状态机挂到另一条 Channel 上"，外加 rev 21 没有的三件事：
// 一次性令牌、任务表（续传 + 状态推送）、多任务并行。

#include "nycdesk/session/file_channel.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

#include "drop_log_keys.hpp"
#include "nycdesk/common/hex.hpp"
#include "nycdesk/crypto/random.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/protocol_dispatch.hpp"

namespace nycdesk {
namespace session {
namespace {

std::uint64_t NowMs(Clock& clock) { return clock.NowUs() / 1000u; }

void UpsertPublishedTask(std::vector<FileTask>& tasks, const FileTask& task) {
  for (auto& item : tasks) {
    if (item.transfer_id == task.transfer_id) {
      item = task;
      return;
    }
  }
  tasks.push_back(task);
  while (tasks.size() > kFileChannelMaxRetainedTasks) {
    bool erased = false;
    for (auto it = tasks.begin(); it != tasks.end(); ++it) {
      if (it->state == protocol::FileTaskState::Done ||
          it->state == protocol::FileTaskState::Failed ||
          it->state == protocol::FileTaskState::Cancelled) {
        tasks.erase(it);
        erased = true;
        break;
      }
    }
    if (!erased) {
      break;
    }
  }
}

void SleepMs(std::uint32_t ms) {
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

constexpr std::uint64_t kDropLogWindowMs = 1000;
constexpr std::uint32_t kDropLogBurst = 5;

// 速率：滑动窗口（最近 1 秒的字节增量）。窗口内没有样本时返回 0（= 未知/暂停），
// 而不是拿"上一次的速率"继续显示 —— 暂停之后界面还写着 12 MB/s 是最坏的一种假状态。
std::uint64_t RateFromSample(std::uint64_t transferred, std::uint64_t now_ms,
                             std::uint64_t* last_bytes, std::uint64_t* last_ms) {
  if (*last_ms == 0) {
    *last_bytes = transferred;
    *last_ms = now_ms;
    return 0;
  }
  const std::uint64_t elapsed = now_ms > *last_ms ? now_ms - *last_ms : 0;
  if (elapsed < 200) {
    return 0;  // 样本太近，算出来的是抖动
  }
  const std::uint64_t delta = transferred > *last_bytes ? transferred - *last_bytes : 0;
  *last_bytes = transferred;
  *last_ms = now_ms;
  return delta * 1000u / elapsed;
}

}  // namespace

std::string NewFileChannelToken() {
  std::array<std::uint8_t, 32> bytes{};
  if (!IsOk(crypto::RandomBytes(bytes.data(), bytes.size()))) {
    // 拿不到 CSPRNG 时绝不退回弱随机：令牌是这条新监听面的唯一门槛。
    return std::string();
  }
  return HexLower(MakeSpan(bytes.data(), bytes.size()));
}

// ---------------------------------------------------------------------------
// 令牌表
// ---------------------------------------------------------------------------

std::string FileChannelTokens::Issue(std::uint64_t now_ms, std::uint32_t ttl_ms) {
  const std::string token = NewFileChannelToken();
  if (token.empty()) {
    return token;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  // 顺手清掉过期的：表里最多同时存在几条（每次会话一条），不清也不会长，但清了
  // "过期令牌还在表里"这件事就不会被误读成"它还有效"。
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (it->second.expires_at_ms <= now_ms) {
      it = entries_.erase(it);
    } else {
      ++it;
    }
  }
  entries_[token] = Entry{now_ms + ttl_ms};
  return token;
}

bool FileChannelTokens::Consume(std::string_view token, std::uint64_t now_ms) {
  if (token.empty()) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = entries_.find(std::string(token));
  if (found == entries_.end()) {
    return false;
  }
  const bool expired = found->second.expires_at_ms <= now_ms;
  // 无论过期与否都删掉：一次性令牌被尝试过一次就不再是"未使用"状态。
  entries_.erase(found);
  return !expired;
}

void FileChannelTokens::RevokeAll() {
  std::lock_guard<std::mutex> lock(mutex_);
  entries_.clear();
}

std::size_t FileChannelTokens::size() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return entries_.size();
}

// ---------------------------------------------------------------------------
// FileChannelSession
// ---------------------------------------------------------------------------

FileChannelSession::FileChannelSession(transport::Channel& channel, Clock& clock,
                                       FileReceivePolicy policy, std::uint8_t max_tasks,
                                       std::uint64_t max_bytes)
    : channel_(channel), clock_(clock), policy_(std::move(policy)),
      max_tasks_(max_tasks == 0 ? 1 : max_tasks), max_bytes_(max_bytes) {
  drop_log_budget_ = kDropLogBurst;
  // 接收端池：每个槽一次只服务一条传输（rev 21 的状态机就是这样），池的大小 = 并行上限。
  // 为什么不是"一个接收端排队"：排队会让第二条 offer 收到 Busy，而用户同时拖两个文件
  // 是完全正常的操作 —— 那会表现成"第二个文件被对方拒绝"。
  for (std::uint8_t index = 0; index < max_tasks_; ++index) {
    auto receiver = std::make_unique<FileTransferReceiver>(channel_, clock_, policy_);
    FileTransferReceiver* raw_receiver = receiver.get();
    receiver->set_progress_handler([this, raw_receiver](std::uint64_t received,
                                                        std::uint64_t total) {
      const std::string id = raw_receiver->transfer_id();
      if (id.empty()) {
        return;
      }
      FileTask& task = UpsertTask(id);
      task.transferred = received;
      if (total > 0) {
        task.total = total;
      }
      if (task.state == protocol::FileTaskState::Pending) {
        task.state = protocol::FileTaskState::Active;
      }
      Publish(task, false);
    });
    receiver->set_result_handler([this](const FileReceiveResult& result) {
      // 结果按 transfer_id 归属：同名文件并发时按名字找会记到另一条任务上（S-13）。
      FileTask* matched = nullptr;
      if (!result.transfer_id.empty()) {
        matched = FindTask(result.transfer_id);
      }
      if (matched == nullptr) {
        for (auto& entry : tasks_) {
          FileTask& task = entry.second;
          if (task.sending || task.name != result.name) {
            continue;
          }
          if (task.state == protocol::FileTaskState::Done ||
              task.state == protocol::FileTaskState::Failed ||
              task.state == protocol::FileTaskState::Cancelled) {
            continue;
          }
          matched = &task;
          break;
        }
      }
      if (matched != nullptr && !matched->sending) {
        matched->transferred = result.ok ? result.size : matched->transferred;
        matched->state =
            result.ok ? protocol::FileTaskState::Done : protocol::FileTaskState::Failed;
        if (!result.ok) {
          matched->error_code = result.error.empty() ? "FILE_IO_ERROR" : result.error;
        }
        Publish(*matched, true);
      }
      if (receive_result_sink_) {
        try {
          receive_result_sink_(result);
        } catch (...) {
        }
      }
    });
    receivers_.push_back(std::move(receiver));
  }
}

FileChannelSession::~FileChannelSession() = default;

void FileChannelSession::set_target_resolver(FileTransferReceiver::TargetResolver resolver) {
  target_resolver_ = std::move(resolver);
  for (auto& receiver : receivers_) {
    receiver->set_target_resolver(target_resolver_);
  }
}

Status FileChannelSession::Offer(const std::string& path, FileDirection direction,
                                 std::uint64_t resume_from, const std::string& remote_dir,
                                 const std::string& offer_name) {
  if (shutting_down_) {
    return Status::InvalidArgument;
  }
  if (ActiveCount() >= max_tasks_) {
    return Status::Busy;
  }
  auto slot = std::make_unique<SenderSlot>();
  slot->sender = std::make_unique<FileTransferSender>(channel_, clock_);
  slot->sender->set_rate_limit(rate_limit_bps_);
  slot->path = path;
  slot->last_sample_ms = 0;
  slot->last_sent = 0;
  SenderSlot* raw = slot.get();
  raw->sender->set_progress_handler([this, raw](std::uint64_t sent, std::uint64_t total) {
    FileTask& task = UpsertTask(raw->sender->transfer_id());
    task.transferred = sent;
    if (total > 0) {
      task.total = total;
    }
    if (task.state == protocol::FileTaskState::Pending) {
      task.state = protocol::FileTaskState::Active;
    }
    // 采样间隔小于 200ms 时 RateFromSample 返回 0（那是抖动，不是速率）。**不能**把 0
    // 写回去：进度回调是逐块触发的（约 1ms 一次），写回 0 就等于把速率永远清成 0 ——
    // 而 250ms 的发布节流恰好只会挑到那些 0。暂停/结束时由 Pause()/结果回调显式清零。
    const std::uint64_t rate =
        RateFromSample(sent, NowMs(clock_), &raw->last_sent, &raw->last_sample_ms);
    if (rate != 0) {
      task.rate_bps = rate;
    }
    Publish(task, false);
  });
  raw->sender->set_result_handler([this, raw](const FileSendResult& result) {
    raw->finished = true;
    FileTask& task = UpsertTask(raw->sender->transfer_id());
    task.state = result.ok ? protocol::FileTaskState::Done : protocol::FileTaskState::Failed;
    task.transferred = result.ok ? result.size : task.transferred;
    task.rate_bps = 0;
    if (!result.ok) {
      task.error_code = result.error.empty() ? "FILE_IO_ERROR" : result.error;
    }
    Publish(task, true);
    if (send_result_sink_) {
      try {
        send_result_sink_(result);
      } catch (...) {
      }
    }
  });
  const Status offered = raw->sender->Offer(path, direction, resume_from, remote_dir, offer_name);
  if (!IsOk(offered)) {
    return offered;
  }
  FileTask& task = UpsertTask(raw->sender->transfer_id());
  task.direction = direction;
  task.name = raw->sender->name();
  task.total = raw->sender->size();
  task.transferred = 0;
  task.rate_bps = 0;
  task.state = protocol::FileTaskState::Pending;
  task.sending = true;
  task.error_code.clear();
  Publish(task, true);
  senders_.push_back(std::move(slot));
  return Status::Ok;
}

void FileChannelSession::set_rate_limit(std::uint64_t bytes_per_second) {
  rate_limit_bps_ = bytes_per_second;
  for (auto& slot : senders_) {
    if (!slot->finished) {
      slot->sender->set_rate_limit(bytes_per_second);
    }
  }
}

bool FileChannelSession::Cancel(std::string_view transfer_id, std::string_view reason) {
  bool found = false;
  for (auto& slot : senders_) {
    if (slot->sender->transfer_id() == transfer_id) {
      slot->sender->Cancel(reason);
      slot->finished = true;
      found = true;
    }
  }
  for (auto& receiver : receivers_) {
    if (receiver->active() && receiver->transfer_id() == transfer_id) {
      // 本端用户取消也必须通知对端：只清本端会让发送端填满窗口后永远停在 Active。
      receiver->CancelLocal(reason);
      found = true;
    }
  }
  if (found) {
    FileTask& task = UpsertTask(transfer_id);
    task.state = protocol::FileTaskState::Cancelled;
    task.rate_bps = 0;
    Publish(task, true);
  }
  return found;
}

bool FileChannelSession::Pause(std::string_view transfer_id) {
  for (auto& slot : senders_) {
    if (slot->sender->transfer_id() == transfer_id) {
      slot->paused = true;
      FileTask& task = UpsertTask(transfer_id);
      task.state = protocol::FileTaskState::Paused;
      task.rate_bps = 0;
      Publish(task, true);
      // 对端也要知道：它的界面同样在显示这条任务。
      protocol::FileTaskControl control{};
      control.transfer_id = std::string(transfer_id);
      control.action = protocol::FileTaskAction::Pause;
      const std::string body = protocol::EncodeFileTaskControl(control);
      (void)channel_.SendMessage(
          MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
      return true;
    }
  }
  for (auto& receiver : receivers_) {
    if (receiver->active() && receiver->transfer_id() == transfer_id) {
      // 接收侧暂停：本地停发新信用（对端窗口耗尽后自然停下），同时通知对端发送端。
      receiver->Pause();
      FileTask& task = UpsertTask(transfer_id);
      task.state = protocol::FileTaskState::Paused;
      task.rate_bps = 0;
      Publish(task, true);
      protocol::FileTaskControl control{};
      control.transfer_id = std::string(transfer_id);
      control.action = protocol::FileTaskAction::Pause;
      const std::string body = protocol::EncodeFileTaskControl(control);
      (void)channel_.SendMessage(
          MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
      return true;
    }
  }
  return false;
}

bool FileChannelSession::Resume(std::string_view transfer_id) {
  for (auto& slot : senders_) {
    if (slot->sender->transfer_id() == transfer_id) {
      slot->paused = false;
      slot->last_sample_ms = 0;
      slot->sender->ResetStreamTimeout();
      FileTask& task = UpsertTask(transfer_id);
      task.state = protocol::FileTaskState::Active;
      Publish(task, true);
      protocol::FileTaskControl control{};
      control.transfer_id = std::string(transfer_id);
      control.action = protocol::FileTaskAction::Resume;
      const std::string body = protocol::EncodeFileTaskControl(control);
      (void)channel_.SendMessage(
          MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
      return true;
    }
  }
  for (auto& receiver : receivers_) {
    if (receiver->active() && receiver->transfer_id() == transfer_id) {
      // 接收侧继续：先补一条 accept 把窗口重新打开，再通知对端发送端恢复。
      receiver->Resume();
      FileTask& task = UpsertTask(transfer_id);
      task.state = protocol::FileTaskState::Active;
      Publish(task, true);
      protocol::FileTaskControl control{};
      control.transfer_id = std::string(transfer_id);
      control.action = protocol::FileTaskAction::Resume;
      const std::string body = protocol::EncodeFileTaskControl(control);
      (void)channel_.SendMessage(
          MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
      return true;
    }
  }
  return false;
}

void FileChannelSession::LogDropped(const char* kind, const json::Value& root) {
  ++dropped_messages_;
  const std::uint64_t now_ms = NowMs(clock_);
  if (now_ms >= drop_log_window_ms_ && now_ms - drop_log_window_ms_ >= kDropLogWindowMs) {
    drop_log_window_ms_ = now_ms;
    drop_log_budget_ = kDropLogBurst;
    if (drop_log_suppressed_ > 0) {
      std::printf("file_channel_drop_suppressed suppressed=%llu window_ms=%llu\n",
                  static_cast<unsigned long long>(drop_log_suppressed_),
                  static_cast<unsigned long long>(kDropLogWindowMs));
      std::fflush(stdout);
      drop_log_suppressed_ = 0;
    }
  }
  if (drop_log_budget_ == 0) {
    ++drop_log_suppressed_;
    return;
  }
  --drop_log_budget_;
  const std::string keys = DropLogKeysOf(root);
  std::printf("file_channel_dropped kind=%s status=InvalidArgument keys=%s\n", kind,
              keys.c_str());
  std::fflush(stdout);
}

void FileChannelSession::OnMessage(std::string_view text, const json::Value& root) {
  switch (protocol::ClassifyFileMessage(root)) {
    case protocol::FileMessageKind::Offer: {
      protocol::FileOffer message{};
      if (IsOk(protocol::DecodeFileOfferEx(text, &message))) {
        HandleOffer(message);
      } else {
        LogDropped("file_offer", root);
      }
      break;
    }
    case protocol::FileMessageKind::Accept: {
      protocol::FileAccept message{};
      if (IsOk(protocol::DecodeFileAcceptEx(text, &message))) {
        HandleAccept(message);
      } else {
        LogDropped("file_accept", root);
      }
      break;
    }
    case protocol::FileMessageKind::Reject: {
      protocol::FileReject message{};
      if (IsOk(protocol::DecodeFileRejectEx(text, &message))) {
        HandleReject(message);
      } else {
        LogDropped("file_reject", root);
      }
      break;
    }
    case protocol::FileMessageKind::Chunk: {
      protocol::FileChunk message{};
      if (IsOk(protocol::DecodeFileChunkEx(text, &message))) {
        HandleChunk(message);
      } else {
        LogDropped("file_chunk", root);
      }
      break;
    }
    case protocol::FileMessageKind::Done: {
      protocol::FileDone message{};
      if (IsOk(protocol::DecodeFileDoneEx(text, &message))) {
        HandleDone(message);
      } else {
        LogDropped("file_done", root);
      }
      break;
    }
    case protocol::FileMessageKind::Cancel: {
      protocol::FileCancel message{};
      if (IsOk(protocol::DecodeFileCancelEx(text, &message))) {
        HandleCancel(message);
      } else {
        LogDropped("file_cancel", root);
      }
      break;
    }
    case protocol::FileMessageKind::Resume:
      // file_resume 当前不发送也不处理：跨会话自动续传未实现（见头文件），同名文件重发时
      // 靠接收端 .part 实际长度续传。收到时忽略，不建任务。
      break;
    case protocol::FileMessageKind::TaskStatus: {
      protocol::FileTaskStatus message{};
      if (IsOk(protocol::DecodeFileTaskStatusEx(text, &message))) {
        HandleTaskStatus(message);
      } else {
        LogDropped("file_task_status", root);
      }
      break;
    }
    case protocol::FileMessageKind::TaskControl: {
      protocol::FileTaskControl message{};
      if (IsOk(protocol::DecodeFileTaskControlEx(text, &message))) {
        HandleTaskControl(message);
      } else {
        LogDropped("file_task_control", root);
      }
      break;
    }
    case protocol::FileMessageKind::None:
      LogDropped("unknown", root);
      break;
  }
}

void FileChannelSession::HandleOffer(const protocol::FileOffer& offer) {
  // 交互式接收（桌面壳）：策略没开时不自动拒绝，把 offer 挂起等用户点。
  // 自动拒绝会让对端立刻收到 denied —— 用户还没看到对话框，文件就已经被拒了。
  if (!policy_.enabled) {
    if (!offer_sink_) {
      protocol::FileReject reject{};
      reject.transfer_id = offer.transfer_id;
      reject.reason = protocol::FileRejectReason::Denied;
      const std::string body = protocol::EncodeFileReject(reject);
      (void)channel_.SendMessage(
          MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
      return;
    }
    pending_offers_[offer.transfer_id] = offer;
    FileTask& task = UpsertTask(offer.transfer_id);
    task.name = offer.name;
    task.total = offer.size;
    task.transferred = offer.resume_from;
    task.state = protocol::FileTaskState::Pending;
    task.sending = false;
    FileDirection direction = FileDirection::ClientToHost;
    (void)ParseFileDirection(offer.direction, &direction);
    task.direction = direction;
    Publish(task, true);
    try {
      offer_sink_(offer);
    } catch (...) {
    }
    return;
  }
  // 同一 transfer_id 的重发是续传/重试：先放弃旧接收槽（保留 .part），再按新 offer 重开。
  // 否则同名检查会把它当成并发冲突回 Busy，续传路径永远走不到。
  for (auto& slot : receivers_) {
    if (slot->active() && slot->transfer_id() == offer.transfer_id) {
      slot->Abandon("superseded by a new offer");
    }
  }
  FileTransferReceiver* receiver = IdleReceiver();
  if (receiver == nullptr) {
    // 池满：如实回 Busy（可重试），而不是静默丢弃 —— 丢弃会让发送端等到超时。
    protocol::FileReject reject{};
    reject.transfer_id = offer.transfer_id;
    reject.reason = protocol::FileRejectReason::Busy;
    const std::string body = protocol::EncodeFileReject(reject);
    (void)channel_.SendMessage(
        MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
    return;
  }
  if (ReceiverNameActive(offer.name)) {
    // 同名并发会打开同一个 .part 交错写入（S-08）：直接回 Busy，让用户稍后重试。
    protocol::FileReject reject{};
    reject.transfer_id = offer.transfer_id;
    reject.reason = protocol::FileRejectReason::Busy;
    const std::string body = protocol::EncodeFileReject(reject);
    (void)channel_.SendMessage(
        MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
    return;
  }
  if (offer.size > max_bytes_) {
    protocol::FileReject reject{};
    reject.transfer_id = offer.transfer_id;
    reject.reason = protocol::FileRejectReason::TooLarge;
    const std::string body = protocol::EncodeFileReject(reject);
    (void)channel_.SendMessage(
        MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
    return;
  }
  FileTask& task = UpsertTask(offer.transfer_id);
  task.name = offer.name;
  task.total = offer.size;
  task.transferred = offer.resume_from;
  task.state = protocol::FileTaskState::Pending;
  task.sending = false;
  task.error_code.clear();
  FileDirection direction = FileDirection::ClientToHost;
  (void)ParseFileDirection(offer.direction, &direction);
  task.direction = direction;
  Publish(task, true);
  receiver->OnOffer(offer);
}

bool FileChannelSession::AcceptOffer(std::string_view transfer_id, const std::string& directory) {
  const auto fail = [this](const std::string& id, const std::string& name,
                           const std::string& error) {
    if (!receive_result_sink_) {
      return;
    }
    FileReceiveResult result;
    result.ok = false;
    result.transfer_id = id;
    result.name = name;
    result.error = error;
    try {
      receive_result_sink_(result);
    } catch (...) {
    }
  };
  const auto found = pending_offers_.find(std::string(transfer_id));
  if (found == pending_offers_.end()) {
    fail(std::string(transfer_id), std::string(), "offer not found");
    return false;
  }
  const protocol::FileOffer offer = found->second;
  for (auto& slot : receivers_) {
    if (slot->active() && slot->transfer_id() == offer.transfer_id) {
      slot->Abandon("superseded by a new offer");
    }
  }
  FileTransferReceiver* receiver = IdleReceiver();
  if (receiver == nullptr) {
    // 先让 RejectOffer 从 pending_offers_ 里取到这条 offer 并真的把 Busy 发出去，
    // 再回一条接收结果：RejectOffer 只推任务状态（终态被 OnFileTask 忽略），
    // 没有结果回调的话上层（FileTransferBridge）的 active_recv_id_ 永远不复位。
    RejectOffer(transfer_id, protocol::FileRejectReason::Busy);
    fail(offer.transfer_id, offer.name, "busy");
    return false;
  }
  if (ReceiverNameActive(offer.name)) {
    RejectOffer(transfer_id, protocol::FileRejectReason::Busy);
    fail(offer.transfer_id, offer.name, "busy");
    return false;
  }
  pending_offers_.erase(found);
  // 用户选定的目录：与 rev 21 的交互式接收同一口径（落盘目录由用户给，不由对端指定）。
  FileReceivePolicy policy = policy_;
  policy.enabled = true;
  policy.directory = directory;
  receiver->set_policy(policy);
  FileTask& task = UpsertTask(transfer_id);
  task.state = protocol::FileTaskState::Pending;
  Publish(task, true);
  receiver->OnOffer(offer);
  return true;
}

bool FileChannelSession::RejectOffer(std::string_view transfer_id,
                                     protocol::FileRejectReason reason) {
  const auto found = pending_offers_.find(std::string(transfer_id));
  if (found == pending_offers_.end()) {
    return false;
  }
  protocol::FileReject reject{};
  reject.transfer_id = found->second.transfer_id;
  reject.reason = reason;
  const std::string body = protocol::EncodeFileReject(reject);
  (void)channel_.SendMessage(
      MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
  pending_offers_.erase(found);
  FileTask& task = UpsertTask(transfer_id);
  task.state = protocol::FileTaskState::Cancelled;
  task.rate_bps = 0;
  Publish(task, true);
  return true;
}

void FileChannelSession::HandleTaskControl(const protocol::FileTaskControl& control) {
  // 对端要求暂停/继续。发送端停 Pump；接收端停发新信用（并在恢复时补一条 accept）。
  if (control.transfer_id.empty()) {
    return;
  }
  for (auto& slot : senders_) {
    if (slot->sender->transfer_id() != control.transfer_id) {
      continue;
    }
    if (control.action == protocol::FileTaskAction::Pause) {
      slot->paused = true;
      FileTask& task = UpsertTask(control.transfer_id);
      task.state = protocol::FileTaskState::Paused;
      task.rate_bps = 0;
      Publish(task, true);
    } else {
      slot->paused = false;
      slot->last_sample_ms = 0;
      FileTask& task = UpsertTask(control.transfer_id);
      task.state = protocol::FileTaskState::Active;
      Publish(task, true);
    }
    return;
  }
  for (auto& receiver : receivers_) {
    if (!receiver->active() || receiver->transfer_id() != control.transfer_id) {
      continue;
    }
    FileTask& task = UpsertTask(control.transfer_id);
    if (control.action == protocol::FileTaskAction::Pause) {
      receiver->Pause();
      task.state = protocol::FileTaskState::Paused;
      task.rate_bps = 0;
    } else {
      receiver->Resume();
      task.state = protocol::FileTaskState::Active;
    }
    Publish(task, true);
    return;
  }
}

void FileChannelSession::HandleTaskStatus(const protocol::FileTaskStatus& status) {
  // 空 transfer_id 的状态**不建任务**：它不可寻址（暂停/取消都按 id 找），建出来只会
  // 在任务表里留一条永远动不了的幽灵，而它的 id 还会被上层分配成一个 UI id ——
  // 表现是"暂停按钮点了没反应"，日志里只有一行"没有这条在途任务"。
  if (status.transfer_id.empty()) {
    return;
  }
  // 表已满且全是在途任务时忽略对端新 id：否则对端持续发 Active 状态就能让任务表
  // 无限增长（S-13）。有终态任务时照常插入，由 UpsertTask 的 PruneTasks 淘汰最旧终态。
  if (FindTask(status.transfer_id) == nullptr &&
      tasks_.size() >= kFileChannelMaxRetainedTasks) {
    bool has_terminal = false;
    for (const auto& entry : tasks_) {
      const protocol::FileTaskState state = entry.second.state;
      if (state == protocol::FileTaskState::Done ||
          state == protocol::FileTaskState::Failed ||
          state == protocol::FileTaskState::Cancelled) {
        has_terminal = true;
        break;
      }
    }
    if (!has_terminal) {
      return;
    }
  }
  // 对端推来的状态只用于**显示**：本端任务表是权威（它由本地状态机驱动）。
  // 对端没有的任务（例如它刚重启）就建一条，让界面能看到"对方那边还有这条任务"。
  FileTask& task = UpsertTask(status.transfer_id);
  if (task.name.empty()) {
    task.name = status.name;
  }
  if (task.total == 0) {
    task.total = status.total;
  }
  // 只在对端比本端更"靠后"时采纳状态：本端已经 Done 的任务不该被对端一条迟到的
  // Active 拉回去（那会让界面上的勾又变回进度条）。
  const bool local_final = task.state == protocol::FileTaskState::Done ||
                           task.state == protocol::FileTaskState::Failed ||
                           task.state == protocol::FileTaskState::Cancelled;
  if (!local_final) {
    task.state = status.state;
    // 只许前进：对端报的是它**收到**多少，比本端**发出**多少永远慢一点（在途字节）。
    // 直接采纳会让进度条在暂停/恢复的边界上往回跳 —— 用户看到的是"传了又退回去"。
    if (status.transferred > task.transferred) {
      task.transferred = status.transferred;
    }
    task.rate_bps = status.rate_bps;
    task.error_code = status.error_code;
  }
  Publish(task, false);
}

void FileChannelSession::HandleAccept(const protocol::FileAccept& accept) {
  for (auto& slot : senders_) {
    slot->sender->OnAccept(accept);
  }
}

void FileChannelSession::HandleReject(const protocol::FileReject& reject) {
  for (auto& slot : senders_) {
    slot->sender->OnReject(reject);
  }
}

void FileChannelSession::HandleCancel(const protocol::FileCancel& cancel) {
  for (auto& slot : senders_) {
    slot->sender->OnCancel(cancel);
  }
  for (auto& receiver : receivers_) {
    receiver->OnCancel(cancel);
  }
  FileTask* task = FindTask(cancel.transfer_id);
  if (task != nullptr && task->state != protocol::FileTaskState::Done) {
    task->state = protocol::FileTaskState::Cancelled;
    task->rate_bps = 0;
    Publish(*task, true);
  }
}

void FileChannelSession::HandleChunk(const protocol::FileChunk& chunk) {
  for (auto& receiver : receivers_) {
    receiver->OnChunk(chunk);
  }
}

void FileChannelSession::HandleDone(const protocol::FileDone& done) {
  FileTask* task = FindTask(done.transfer_id);
  if (task != nullptr && !task->sending) {
    task->state = protocol::FileTaskState::Verifying;
    task->rate_bps = 0;
    Publish(*task, true);
  }
  for (auto& receiver : receivers_) {
    receiver->OnDone(done);
  }
}

void FileChannelSession::Pump() {
  const std::uint64_t now = NowMs(clock_);
  for (auto& slot : senders_) {
    if (slot->finished || slot->paused) {
      continue;
    }
    (void)slot->sender->Pump();
  }
  ReapFinished();
  // 状态心跳：即使没有新进度，也每 2 秒重推一次在途任务 —— 对端界面据此判断
  // "这条任务还活着"，而不是靠"多久没更新"去猜。
  for (auto& entry : tasks_) {
    FileTask& task = entry.second;
    if (task.state != protocol::FileTaskState::Active &&
        task.state != protocol::FileTaskState::Verifying) {
      continue;
    }
    const auto published = last_publish_ms_.find(entry.first);
    const std::uint64_t last = published == last_publish_ms_.end() ? 0 : published->second;
    if (now >= last && now - last >= kFileTaskStatusIntervalMs * 8u) {
      Publish(task, true);
    }
  }
}

void FileChannelSession::Shutdown(std::string_view reason) {
  if (shutting_down_) {
    return;
  }
  shutting_down_ = true;
  for (auto& slot : senders_) {
    if (!slot->finished) {
      slot->sender->Cancel(reason);
    }
  }
  senders_.clear();
  for (auto& receiver : receivers_) {
    if (receiver->active()) {
      // **Abandon 而不是 OnCancel**：这里是链路断了，不是对端取消了。
      // 用 OnCancel 会删掉 .part，于是"断链续传"这条硬要求在文件通道上直接失效 ——
      // 实测：杀掉客户端后宿主把 112 MB 的 .part 删了，重启只能从头再来。
      receiver->Abandon(reason.empty() ? "channel closed" : reason);
    }
  }
}

std::vector<FileTask> FileChannelSession::Tasks() const {
  std::vector<FileTask> out;
  out.reserve(tasks_.size());
  for (const auto& entry : tasks_) {
    out.push_back(entry.second);
  }
  return out;
}

bool FileChannelSession::Active() const { return ActiveCount() > 0; }

FileTask* FileChannelSession::FindTask(std::string_view transfer_id) {
  const auto found = tasks_.find(std::string(transfer_id));
  return found == tasks_.end() ? nullptr : &found->second;
}

const FileTask* FileChannelSession::FindTask(std::string_view transfer_id) const {
  const auto found = tasks_.find(std::string(transfer_id));
  return found == tasks_.end() ? nullptr : &found->second;
}

FileTask& FileChannelSession::UpsertTask(std::string_view transfer_id) {
  const std::string key(transfer_id);
  auto found = tasks_.find(key);
  if (found == tasks_.end()) {
    FileTask& task = tasks_[key];
    // 任务表以 map 的键为准，但 FileTask 自己也带一份 transfer_id —— 它要进
    // file_task_status，也是上层按 id 找任务的唯一依据。
    //
    // 不在这里补上的后果（NYCD-328 阶段三实测）：任务表里每一条的 transfer_id 都是空串，
    // 状态消息发出去没有 id，对端建出一条不可寻址的幽灵任务，暂停/取消按 id 全部落空 ——
    // 而日志里只有一行"没有这条在途任务"，看起来像按钮没接上。
    task.transfer_id = key;
    task_order_.push_back(key);
    PruneTasks();
    return task;
  }
  if (found->second.transfer_id.empty()) {
    found->second.transfer_id = key;
  }
  return found->second;
}

void FileChannelSession::PruneTasks() {
  while (tasks_.size() > kFileChannelMaxRetainedTasks) {
    bool erased = false;
    for (auto it = task_order_.begin(); it != task_order_.end(); ++it) {
      auto found = tasks_.find(*it);
      if (found == tasks_.end()) {
        task_order_.erase(it);
        erased = true;
        break;
      }
      const protocol::FileTaskState state = found->second.state;
      if (state == protocol::FileTaskState::Done ||
          state == protocol::FileTaskState::Failed ||
          state == protocol::FileTaskState::Cancelled) {
        last_publish_ms_.erase(*it);
        tasks_.erase(found);
        task_order_.erase(it);
        erased = true;
        break;
      }
    }
    if (!erased) {
      break;  // 全是在途任务：不淘汰
    }
  }
  for (auto it = last_publish_ms_.begin(); it != last_publish_ms_.end();) {
    if (tasks_.find(it->first) == tasks_.end()) {
      it = last_publish_ms_.erase(it);
    } else {
      ++it;
    }
  }
}

bool FileChannelSession::ReceiverNameActive(const std::string& name) const {
  for (const auto& receiver : receivers_) {
    if (receiver->active() && receiver->name() == name) {
      return true;
    }
  }
  return false;
}

void FileChannelSession::Publish(const FileTask& task, bool force) {
  const std::uint64_t now = NowMs(clock_);
  const auto found = last_publish_ms_.find(task.transfer_id);
  const std::uint64_t last = found == last_publish_ms_.end() ? 0 : found->second;
  if (!force && now >= last && now - last < kFileTaskStatusIntervalMs) {
    return;
  }
  last_publish_ms_[task.transfer_id] = now;
  protocol::FileTaskStatus status{};
  status.transfer_id = task.transfer_id;
  status.direction = FileDirectionWireName(task.direction);
  status.name = task.name;
  status.transferred = task.transferred;
  status.total = task.total;
  status.rate_bps = task.rate_bps;
  status.state = task.state;
  status.error_code = task.error_code;
  const std::string body = protocol::EncodeFileTaskStatus(status);
  (void)channel_.SendMessage(
      MakeSpan(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()));
  if (status_sink_) {
    try {
      status_sink_(task);
    } catch (...) {
    }
  }
}

void FileChannelSession::PublishAll(bool force) {
  for (const auto& entry : tasks_) {
    Publish(entry.second, force);
  }
}

void FileChannelSession::ReapFinished() {
  senders_.erase(std::remove_if(senders_.begin(), senders_.end(),
                                [](const std::unique_ptr<SenderSlot>& slot) {
                                  return slot->finished;
                                }),
                 senders_.end());
}

std::size_t FileChannelSession::ActiveCount() const {
  std::size_t count = 0;
  for (const auto& slot : senders_) {
    if (!slot->finished) {
      ++count;
    }
  }
  for (const auto& receiver : receivers_) {
    if (receiver->active()) {
      ++count;
    }
  }
  return count;
}

FileTransferReceiver* FileChannelSession::IdleReceiver() {
  for (auto& receiver : receivers_) {
    if (!receiver->active()) {
      return receiver.get();
    }
  }
  return nullptr;
}

// ---------------------------------------------------------------------------
// 宿主侧
// ---------------------------------------------------------------------------

FileChannelServer::FileChannelServer() = default;

FileChannelServer::~FileChannelServer() { Close(); }

Status FileChannelServer::Open(const FileChannelServerConfig& config) {
  if (open_) {
    return Status::InvalidArgument;
  }
  config_ = config;
  transport::Listener* listener = nullptr;
  const Status opened = transport::OpenListener(config.bind_addr.c_str(), config.port, &listener);
  if (!IsOk(opened)) {
    std::fprintf(stderr, "host: 文件通道监听 %s:%u 失败（%s）\n", config.bind_addr.c_str(),
                 static_cast<unsigned>(config.port), StatusName(opened));
    return opened;
  }
  listener_ = listener;
  bound_port_ = listener->bound_port();
  open_ = true;
  running_.store(true);
  thread_ = std::thread([this]() { Run(); });
  return Status::Ok;
}

void FileChannelServer::Close() {
  if (!open_) {
    return;
  }
  running_.store(false);
  if (thread_.joinable()) {
    thread_.join();
  }
  if (listener_ != nullptr) {
    listener_->Close();
    delete listener_;
    listener_ = nullptr;
  }
  open_ = false;
  connected_.store(false);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    session_armed_.store(false);
    ++session_generation_;
    tokens_.RevokeAll();
    requests_.clear();
    policy_ = FileReceivePolicy{};
    resolver_ = nullptr;
    active_connection_ = false;
  }
  state_cv_.notify_all();
}

void FileChannelServer::ReleaseActiveConnection() {
  connected_.store(false);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    active_connection_ = false;
  }
  state_cv_.notify_all();
}

std::string FileChannelServer::BeginSession(FileReceivePolicy policy,
                                            FileTransferReceiver::TargetResolver resolver) {
  if (!open_) {
    return std::string();
  }
  SteadyClock clock;
  std::unique_lock<std::mutex> lock(mutex_);
  // 上一场会话的令牌、连接、resolver 一律不能带进这一场：旧 resolver 捕获的是上一场
  // RunHost 栈上的对象，旧连接不关还会让新主控端拨号拿到 FILE_CHANNEL_BUSY。
  session_armed_.store(false);
  ++session_generation_;
  tokens_.RevokeAll();
  requests_.clear();
  policy_ = FileReceivePolicy{};
  resolver_ = nullptr;
  state_cv_.wait(lock, [this]() { return !active_connection_; });
  policy_ = std::move(policy);
  resolver_ = std::move(resolver);
  session_armed_.store(true);
  ++session_generation_;
  return tokens_.Issue(NowMs(clock), config_.token_ttl_ms);
}

void FileChannelServer::EndSession() {
  std::unique_lock<std::mutex> lock(mutex_);
  session_armed_.store(false);
  ++session_generation_;
  tokens_.RevokeAll();
  requests_.clear();
  policy_ = FileReceivePolicy{};
  resolver_ = nullptr;
  // 等 worker 真正离开这场会话：它手里还有 resolver 的拷贝（引用会话栈上的对象）。
  state_cv_.wait(lock, [this]() { return !active_connection_; });
}

bool FileChannelServer::RequestSend(const std::string& path, std::uint64_t resume_from) {
  if (!connected_.load()) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = Request::Kind::kSend;
  request.text = path;
  request.offset = resume_from;
  requests_.push_back(std::move(request));
  return true;
}

bool FileChannelServer::Cancel(std::string_view transfer_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = Request::Kind::kCancel;
  request.text = std::string(transfer_id);
  requests_.push_back(std::move(request));
  return true;
}

bool FileChannelServer::Pause(std::string_view transfer_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = Request::Kind::kPause;
  request.text = std::string(transfer_id);
  requests_.push_back(std::move(request));
  return true;
}

bool FileChannelServer::Resume(std::string_view transfer_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = Request::Kind::kResume;
  request.text = std::string(transfer_id);
  requests_.push_back(std::move(request));
  return true;
}

bool FileChannelServer::connected() const { return connected_.load(); }

void FileChannelServer::set_status_sink(FileChannelSession::StatusSink sink) {
  std::lock_guard<std::mutex> lock(mutex_);
  status_sink_ = std::move(sink);
}

void FileChannelServer::set_receive_result_sink(FileChannelSession::ReceiveResultSink sink) {
  std::lock_guard<std::mutex> lock(mutex_);
  receive_result_sink_ = std::move(sink);
}

void FileChannelServer::set_send_result_sink(FileChannelSession::SendResultSink sink) {
  std::lock_guard<std::mutex> lock(mutex_);
  send_result_sink_ = std::move(sink);
}

std::vector<FileTask> FileChannelServer::Tasks() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return last_tasks_;
}

void FileChannelServer::PublishStatus(const FileTask& task) {
  FileChannelSession::StatusSink sink;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // 任务表快照：会话线程读它来回答"现在有哪些任务"（FFI 的 snapshot 接口）。
    UpsertPublishedTask(last_tasks_, task);
    sink = status_sink_;
  }
  if (sink) {
    try {
      sink(task);
    } catch (...) {
    }
  }
}

void FileChannelServer::Run() {
  SteadyClock clock;
  while (running_.load()) {
    if (!session_armed_.load()) {
      SleepMs(50);
      continue;
    }
    if (connected_.load()) {
      SleepMs(10);  // ServeLoop 在 AcceptConnection 里跑完才回到这里
      continue;
    }
    if (!AcceptConnection(100)) {
      SleepMs(10);
    }
  }
}

bool FileChannelServer::AcceptConnection(std::uint32_t poll_ms) {
  if (listener_ == nullptr) {
    return false;
  }
  std::uint64_t generation = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!session_armed_.load()) {
      return false;
    }
    generation = session_generation_.load();
  }
  const auto armed = [this, generation]() {
    return running_.load() && session_armed_.load() &&
           session_generation_.load() == generation;
  };
  transport::Socket* raw = nullptr;
  const Status accepted = listener_->Accept(&raw, poll_ms);
  if (!IsOk(accepted) || raw == nullptr) {
    return false;
  }
  std::unique_ptr<transport::Socket> owner(raw);
  if (!armed()) {
    return false;
  }
  std::unique_ptr<transport::Socket> tls_socket;
  const Status tls = transport::AcceptSession(std::move(owner), config_.tls_identity,
                                              config_.handshake_ms, &tls_socket);
  if (!IsOk(tls) || tls_socket == nullptr) {
    std::fprintf(stderr, "host: 文件通道 TLS 握手失败（%s）\n", StatusName(tls));
    return false;
  }
  if (!armed()) {
    return false;
  }
  SteadyClock clock;
  transport::ChannelConfig channel_config;
  auto channel = transport::MakeConnectedChannel(std::move(tls_socket), channel_config, clock);

  // 第一条消息必须是 hello。给它一个**有界**窗口：没有令牌的连接不许占着线程。
  const std::uint64_t deadline = NowMs(clock) + config_.handshake_ms;
  std::vector<std::uint8_t> payload;
  protocol::FileChannelHello hello{};
  bool got_hello = false;
  while (NowMs(clock) < deadline && armed()) {
    (void)channel->Tick(NowMs(clock));
    while (channel->PollMessage(&payload) == Status::Ok) {
      const std::string text(reinterpret_cast<const char*>(payload.data()), payload.size());
      json::Value root;
      if (IsOk(json::Parse(text, &root)) && root.Find("token") != nullptr &&
          IsOk(protocol::DecodeFileChannelHelloEx(text, &hello))) {
        got_hello = true;
        break;
      }
      // 第一条不是 hello：直接断链，不解析、不回应（不给探测者任何反馈）。
      if (IsOk(json::Parse(text, &root))) {
        const std::string keys = DropLogKeysOf(root);
        std::printf("file_channel_dropped kind=handshake status=InvalidArgument keys=%s\n",
                    keys.c_str());
        std::fflush(stdout);
      }
      std::fprintf(stderr, "host: 文件通道第一条消息不是 hello，断开\n");
      channel->Close();
      return false;
    }
    if (got_hello) {
      break;
    }
    if (channel->state() != transport::ChannelState::Open) {
      channel->Close();
      return false;
    }
    SleepMs(2);
  }
  if (!got_hello) {
    std::fprintf(stderr, "host: 文件通道 %ums 内没有收到 hello，断开\n", config_.handshake_ms);
    channel->Close();
    return false;
  }
  if (!armed()) {
    channel->Close();
    return false;
  }

  protocol::FileChannelReady ready{};
  ready.max_tasks = config_.max_tasks;
  ready.max_bytes = config_.max_bytes;
  if (hello.version != kFileChannelVersion) {
    ready.ok = false;
    ready.error_code = "FILE_CHANNEL_VERSION_UNSUPPORTED";
    ready.message = "unsupported file channel version";
  } else {
    bool consumed = false;
    bool stale = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!session_armed_.load() || session_generation_.load() != generation) {
        stale = true;
      } else {
        consumed = tokens_.Consume(hello.token, NowMs(clock));
      }
    }
    if (stale) {
      channel->Close();
      return false;
    }
    if (!consumed) {
      ready.ok = false;
      // 过期与不认识在 wire 上是两个码：前者说明"太慢"，后者说明"令牌不对"。
      // 这里无法区分（Consume 已经把条目删了），统一报 Invalid —— 两者的处置相同
      // （重新等一条 file_channel），而编一个"过期"会让日志说谎。
      ready.error_code = "FILE_CHANNEL_TOKEN_INVALID";
      ready.message = "file channel token rejected";
    } else if (connected_.load()) {
      ready.ok = false;
      ready.error_code = "FILE_CHANNEL_BUSY";
      ready.message = "a file channel is already connected";
    } else {
      ready.ok = true;
    }
  }
  const std::string ready_body = protocol::EncodeFileChannelReady(ready);
  (void)channel->SendMessage(
      MakeSpan(reinterpret_cast<const std::uint8_t*>(ready_body.data()), ready_body.size()));
  if (!ready.ok) {
    // 把 ready 真的写出去再断：直接 Close 会让对端只看到"连接被重置"，
    // 而它需要那个 error_code 来决定是重连还是退回会话通道。
    for (int round = 0; round < 50; ++round) {
      (void)channel->Tick(NowMs(clock));
      if (channel->stats().send_queue_bytes == 0) {
        break;
      }
      SleepMs(2);
    }
    channel->Close();
    return false;
  }

  FileReceivePolicy policy;
  FileTransferReceiver::TargetResolver resolver;
  FileChannelSession::StatusSink status_sink;
  FileChannelSession::ReceiveResultSink receive_sink;
  FileChannelSession::SendResultSink send_sink;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!session_armed_.load() || session_generation_.load() != generation) {
      channel->Close();
      return false;
    }
    policy = policy_;
    resolver = resolver_;
    status_sink = status_sink_;
    receive_sink = receive_result_sink_;
    send_sink = send_result_sink_;
    active_connection_ = true;
  }
  std::uint64_t dropped_messages = 0;
  {
    FileChannelSession session(*channel, clock, policy, config_.max_tasks, config_.max_bytes);
    session.set_target_resolver(resolver);
    session.set_status_sink([this](const FileTask& task) { PublishStatus(task); });
    session.set_receive_result_sink(receive_sink);
    session.set_send_result_sink(send_sink);
    connected_.store(true);
    std::printf("file_channel=connected\n");
    std::fflush(stdout);

    // 服务循环：收消息 → 泵发送端 → 处理会话线程投递的请求。
    while (armed()) {
      const std::uint64_t now = NowMs(clock);
      (void)channel->Tick(now);
      bool got = false;
      while (channel->PollMessage(&payload) == Status::Ok) {
        got = true;
        const std::string text(reinterpret_cast<const char*>(payload.data()), payload.size());
        json::Value root;
        if (IsOk(json::Parse(text, &root))) {
          session.OnMessage(text, root);
        } else {
          json::Value empty = json::Value::MakeObject();
          session.LogDropped("invalid_json", empty);
        }
      }
      session.Pump();
      DrainRequests(session);
      if (channel->state() != transport::ChannelState::Open) {
        break;
      }
      if (!got) {
        SleepMs(1);
      }
    }
    session.Shutdown("file channel closed");
    channel->Close();
    dropped_messages = session.dropped_messages();
  }
  ReleaseActiveConnection();
  if (dropped_messages > 0) {
    std::printf("file_channel_dropped_total count=%llu\n",
                static_cast<unsigned long long>(dropped_messages));
    std::fflush(stdout);
  }
  std::printf("file_channel=disconnected\n");
  std::fflush(stdout);
  return true;
}

void FileChannelServer::DrainRequests(FileChannelSession& session) {
  std::deque<Request> pending;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pending.swap(requests_);
  }
  for (const Request& request : pending) {
    switch (request.kind) {
      case Request::Kind::kSend: {
        const Status offered = session.Offer(request.text, FileDirection::HostToClient,
                                             request.offset);
        if (!IsOk(offered)) {
          std::fprintf(stderr, "host: 文件通道发起发送失败（%s）\n", StatusName(offered));
        }
        break;
      }
      case Request::Kind::kCancel:
        (void)session.Cancel(request.text, "cancelled by host");
        break;
      case Request::Kind::kPause:
        // 失败必须留一行：`(void)` 掉之后，「暂停按钮点了没反应」在日志里完全没有痕迹，
        // 而它最可能的原因是任务已经结束（id 过期）—— 那与"暂停功能坏了"是两件事。
        if (!session.Pause(request.text)) {
          std::fprintf(stderr, "client: 文件通道暂停失败（没有这条在途任务：%s）\n",
                       request.text.c_str());
        }
        break;
      case Request::Kind::kResume:
        if (!session.Resume(request.text)) {
          std::fprintf(stderr, "client: 文件通道继续失败（没有这条在途任务：%s）\n",
                       request.text.c_str());
        }
        break;
    }
  }
}

// ---------------------------------------------------------------------------
// 主控端
// ---------------------------------------------------------------------------

FileChannelClient::FileChannelClient() = default;

FileChannelClient::~FileChannelClient() { Stop(); }

Status FileChannelClient::Start(const FileChannelClientConfig& config) {
  if (running_.load()) {
    return Status::InvalidArgument;
  }
  // 文件通道协议没有 SRP：TLS 开启时必须钉宿主身份，空 pin 的 TLS 等于接受任意证书。
  if (config.tls.enabled && config.tls.peer_spki_pin_sha256_hex.empty()) {
    return Status::InvalidArgument;
  }
  config_ = config;
  failed_.store(false);
  connected_.store(false);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    error_.clear();
    requests_.clear();
  }
  running_.store(true);
  thread_ = std::thread([this]() { Run(); });
  return Status::Ok;
}

void FileChannelClient::Stop() {
  if (!running_.load() && !thread_.joinable()) {
    return;
  }
  running_.store(false);
  if (thread_.joinable()) {
    thread_.join();
  }
  connected_.store(false);
}

std::string FileChannelClient::error() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return error_;
}

Status FileChannelClient::Offer(const std::string& path, std::uint64_t resume_from,
                                const std::string& target_dir, const std::string& name_override) {
  if (!connected_.load()) {
    return Status::IoError;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = Request::Kind::kSend;
  request.text = path;
  request.offset = resume_from;
  request.target_dir = target_dir;
  request.name = name_override;
  requests_.push_back(std::move(request));
  return Status::Ok;
}

bool FileChannelClient::Cancel(std::string_view transfer_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = Request::Kind::kCancel;
  request.text = std::string(transfer_id);
  requests_.push_back(std::move(request));
  return true;
}

void FileChannelClient::set_rate_limit(std::uint64_t bytes_per_second) {
  std::lock_guard<std::mutex> lock(mutex_);
  rate_limit_bps_ = bytes_per_second;
}

bool FileChannelClient::Pause(std::string_view transfer_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = Request::Kind::kPause;
  request.text = std::string(transfer_id);
  requests_.push_back(std::move(request));
  return true;
}

bool FileChannelClient::Resume(std::string_view transfer_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = Request::Kind::kResume;
  request.text = std::string(transfer_id);
  requests_.push_back(std::move(request));
  return true;
}

void FileChannelClient::set_offer_sink(FileChannelSession::OfferSink sink) {
  std::lock_guard<std::mutex> lock(mutex_);
  offer_sink_ = std::move(sink);
}

bool FileChannelClient::AcceptOffer(std::string_view transfer_id, const std::string& directory) {
  if (!connected_.load()) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = Request::Kind::kAccept;
  request.text = std::string(transfer_id);
  request.directory = directory;
  requests_.push_back(std::move(request));
  return true;
}

bool FileChannelClient::RejectOffer(std::string_view transfer_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  Request request;
  request.kind = Request::Kind::kReject;
  request.text = std::string(transfer_id);
  requests_.push_back(std::move(request));
  return true;
}

void FileChannelClient::set_status_sink(FileChannelSession::StatusSink sink) {
  std::lock_guard<std::mutex> lock(mutex_);
  status_sink_ = std::move(sink);
}

void FileChannelClient::set_receive_result_sink(FileChannelSession::ReceiveResultSink sink) {
  std::lock_guard<std::mutex> lock(mutex_);
  receive_result_sink_ = std::move(sink);
}

void FileChannelClient::set_send_result_sink(FileChannelSession::SendResultSink sink) {
  std::lock_guard<std::mutex> lock(mutex_);
  send_result_sink_ = std::move(sink);
}

std::vector<FileTask> FileChannelClient::Tasks() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return last_tasks_;
}

void FileChannelClient::PublishStatus(const FileTask& task) {
  FileChannelSession::StatusSink sink;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    UpsertPublishedTask(last_tasks_, task);
    sink = status_sink_;
  }
  if (sink) {
    try {
      sink(task);
    } catch (...) {
    }
  }
}

void FileChannelClient::Run() {
  SteadyClock clock;
  transport::Endpoint endpoint{};
  std::snprintf(endpoint.host, sizeof(endpoint.host), "%s", config_.host.c_str());
  endpoint.port = config_.port;
  transport::Socket* raw = nullptr;
  const Status dialed = transport::DialSession(endpoint, config_.tls, config_.connect_timeout_ms, &raw);
  if (!IsOk(dialed) || raw == nullptr) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      error_ = std::string("文件通道拨号失败（") + StatusName(dialed) + "）";
    }
    failed_.store(true);
    running_.store(false);
    return;
  }
  std::unique_ptr<transport::Socket> socket(raw);
  transport::ChannelConfig channel_config;
  auto channel = transport::MakeConnectedChannel(std::move(socket), channel_config, clock);

  protocol::FileChannelHello hello{};
  hello.token = config_.token;
  hello.version = kFileChannelVersion;
  const std::string hello_body = protocol::EncodeFileChannelHello(hello);
  (void)channel->SendMessage(
      MakeSpan(reinterpret_cast<const std::uint8_t*>(hello_body.data()), hello_body.size()));

  const std::uint64_t deadline = NowMs(clock) + config_.connect_timeout_ms;
  std::vector<std::uint8_t> payload;
  bool ready_ok = false;
  while (NowMs(clock) < deadline && running_.load()) {
    (void)channel->Tick(NowMs(clock));
    while (channel->PollMessage(&payload) == Status::Ok) {
      const std::string text(reinterpret_cast<const char*>(payload.data()), payload.size());
      json::Value root;
      if (!IsOk(json::Parse(text, &root)) || root.Find("max_tasks") == nullptr) {
        continue;
      }
      protocol::FileChannelReady ready{};
      if (!IsOk(protocol::DecodeFileChannelReadyEx(text, &ready))) {
        continue;
      }
      if (!ready.ok) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_ = ready.message.empty() ? ready.error_code : ready.message;
        failed_.store(true);
        channel->Close();
        running_.store(false);
        return;
      }
      ready_ok = true;
      break;
    }
    if (ready_ok) {
      break;
    }
    SleepMs(2);
  }
  if (!ready_ok) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      error_ = "文件通道握手超时";
    }
    failed_.store(true);
    channel->Close();
    running_.store(false);
    return;
  }

  FileChannelSession::StatusSink status_sink;
  FileChannelSession::ReceiveResultSink receive_sink;
  FileChannelSession::SendResultSink send_sink;
  FileChannelSession::OfferSink offer_sink;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    status_sink = status_sink_;
    receive_sink = receive_result_sink_;
    send_sink = send_result_sink_;
    offer_sink = offer_sink_;
  }
  FileChannelSession session(*channel, clock, config_.policy, config_.max_tasks, config_.max_bytes);
  session.set_status_sink([this](const FileTask& task) { PublishStatus(task); });
  session.set_receive_result_sink(receive_sink);
  session.set_send_result_sink(send_sink);
  session.set_offer_sink(offer_sink);
  {
    // 限速在 Start 之前设也生效：会话建好之后立刻下发。
    std::lock_guard<std::mutex> lock(mutex_);
    session.set_rate_limit(rate_limit_bps_);
  }
  connected_.store(true);

  while (running_.load()) {
    const std::uint64_t now = NowMs(clock);
    (void)channel->Tick(now);
    bool got = false;
    while (channel->PollMessage(&payload) == Status::Ok) {
      got = true;
      const std::string text(reinterpret_cast<const char*>(payload.data()), payload.size());
      json::Value root;
      if (IsOk(json::Parse(text, &root))) {
        session.OnMessage(text, root);
      }
    }
    session.Pump();
    DrainRequests(session);
    if (channel->state() != transport::ChannelState::Open) {
      break;
    }
    if (!got) {
      SleepMs(1);
    }
  }
  session.Shutdown("file channel closed");
  channel->Close();
  connected_.store(false);
}

void FileChannelClient::DrainRequests(FileChannelSession& session) {
  std::deque<Request> pending;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pending.swap(requests_);
  }
  for (const Request& request : pending) {
    switch (request.kind) {
      case Request::Kind::kSend: {
        const Status offered = session.Offer(request.text, FileDirection::ClientToHost,
                                             request.offset, request.target_dir, request.name);
        if (!IsOk(offered)) {
          std::fprintf(stderr, "client: 文件通道发起发送失败（%s）\n", StatusName(offered));
        }
        break;
      }
      case Request::Kind::kCancel:
        (void)session.Cancel(request.text, "cancelled by client");
        break;
      case Request::Kind::kPause:
        // 失败必须留一行：`(void)` 掉之后，「暂停按钮点了没反应」在日志里完全没有痕迹，
        // 而它最可能的原因是任务已经结束（id 过期）—— 那与"暂停功能坏了"是两件事。
        if (!session.Pause(request.text)) {
          std::fprintf(stderr, "client: 文件通道暂停失败（没有这条在途任务：%s）\n",
                       request.text.c_str());
        }
        break;
      case Request::Kind::kResume:
        if (!session.Resume(request.text)) {
          std::fprintf(stderr, "client: 文件通道继续失败（没有这条在途任务：%s）\n",
                       request.text.c_str());
        }
        break;
      case Request::Kind::kAccept:
        (void)session.AcceptOffer(request.text, request.directory);
        break;
      case Request::Kind::kReject:
        (void)session.RejectOffer(request.text, protocol::FileRejectReason::Denied);
        break;
    }
  }
}

}  // namespace session
}  // namespace nycdesk
