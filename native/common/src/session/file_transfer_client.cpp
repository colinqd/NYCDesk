// 主控端的文件互传会话循环（--send-file / --recv-dir）。
//
// 为什么单独一个 TU 而不是塞进 client_runner.cpp：那个文件已经 950 行，而这条路径与视频
// 接收/回声是互斥的三种模式之一；分开之后"文件模式"的终止条件（发完/收完）只在一处可读。
//
// 语义（也是 e2e 的口径）：
//   * --send-file：把这一份文件发给宿主，发完（成功或失败）即退出；
//   * --recv-dir：等宿主发来文件，接到第一份并校验成功即退出；
//   * 两个都给：两个条件都满足才退出（双向同时传）。
//
// ★ 为什么这里**必须**走 FileTransferBridge 而不是自己拿 FileTransferSender/Receiver：
//   本文件的第一版正是自己拿的那两个状态机，于是它只认识 rev 21 的会话内文件族 ——
//   独立文件通道（rev 33）公告了、连上了，而这条路径一次都没用过它。
//   表现是 E2E 全绿、`file_channel=ready` 打了 8 次、`file_channel_recv_done` 0 次：
//   **通道建好了，传输全走了画面那条链路**，而这条通道存在的理由（不占画面带宽）
//   被悄悄绕过了。桥里已经有"公告到了先等 5 秒再决定落哪条路"的逻辑，自己再写一份
//   必然分歧 —— 所以这里改成复用桥，两条路（CLI 一次性 / 桌面常驻）走同一段产品代码。

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/session/client_runner.hpp"
#include "nycdesk/session/file_transfer.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "nycdesk/transport/send_queue.hpp"

namespace nycdesk {
namespace session {
namespace {

std::uint64_t NowMs(Clock& clock) { return clock.NowUs() / 1000u; }

// 一次传输的结局行。两条路径的日志必须能分开 —— 这正是本文件被重写的原因。
void LogBridgeResult(const FileTransferBridge::Event& event) {
  // 两条路径的完成行**同名同形**（只差前缀），E2E 的正则对两者都成立：
  //   file_channel_recv_done name=.. path=.. size=.. sha256=.. resume_from=..
  //   file_recv_done         name=.. path=.. size=.. sha256=.. resume_from=..
  // 判据是"file_channel_* 出现次数 = 传输次数，且 file_* 出现 0 次"。
  const bool ok = event.outcome == FileTransferBridge::Outcome::kSent ||
                  event.outcome == FileTransferBridge::Outcome::kReceived;
  if (ok) {
    std::printf("%s_%s_done name=%s path=%s size=%llu sha256=%s resume_from=%llu\n",
                event.via_file_channel ? "file_channel" : "file",
                event.outgoing ? "send" : "recv", event.name.c_str(), event.path.c_str(),
                static_cast<unsigned long long>(event.total), event.sha256_hex.c_str(),
                static_cast<unsigned long long>(event.resume_from));
  } else {
    // 失败不能叫 _done：E2E 的判据是"file_channel_* 次数 = 传输次数"。
    std::printf("%s_%s_failed name=%s error=%s\n",
                event.via_file_channel ? "file_channel" : "file",
                event.outgoing ? "send" : "recv", event.name.c_str(), event.detail.c_str());
  }
  PrintFileTransferResultLine(event);
  std::fflush(stdout);
}

}  // namespace

const char* FileTransferOutcomeName(FileTransferBridge::Outcome outcome) noexcept {
  switch (outcome) {
    case FileTransferBridge::Outcome::kSent:
      return "sent";
    case FileTransferBridge::Outcome::kReceived:
      return "received";
    case FileTransferBridge::Outcome::kFailed:
      return "failed";
    case FileTransferBridge::Outcome::kDeclined:
      return "declined";
    case FileTransferBridge::Outcome::kCancelled:
      return "cancelled";
    case FileTransferBridge::Outcome::kNone:
      break;
  }
  return "none";
}

void PrintFileTransferResultLine(const FileTransferBridge::Event& event) {
  std::printf("file_result id=%u outcome=%s dir=%s transferred=%llu total=%llu name=%s path=%s "
              "detail=%s\n",
              event.id, FileTransferOutcomeName(event.outcome),
              event.outgoing ? "send" : "recv",
              static_cast<unsigned long long>(event.transferred),
              static_cast<unsigned long long>(event.total), event.name.c_str(),
              event.path.c_str(), event.detail.c_str());
}

void HandleIncomingFileOffer(FileTransferBridge& bridge, const FileTransferBridge::Event& event,
                             const std::string& recv_dir) {
  // 默认拒绝：没给 --recv-dir 就立刻回 file_reject，且**留下日志**。
  std::printf("file_offer id=%u name=%s size=%llu direction=host_to_client auto=%s\n", event.id,
              event.name.c_str(), static_cast<unsigned long long>(event.total),
              recv_dir.empty() ? "reject" : "accept");
  if (recv_dir.empty()) {
    (void)bridge.RequestReject(event.id);
  } else {
    (void)bridge.RequestAccept(event.id, recv_dir);
  }
}

std::uint32_t RequestSendFileAndLog(FileTransferBridge& bridge, const std::string& path) {
  const std::uint32_t send_id = bridge.RequestSend(path);
  std::printf("file_offer id=%u name=%s direction=client_to_host\n", send_id, path.c_str());
  std::fflush(stdout);
  return send_id;
}

void AttachFileTransferBridge(const std::shared_ptr<FileTransferBridge>& bridge,
                              PeerSession& session, transport::Channel& channel, Clock& clock,
                              const ClientConfig& config) {
  // 独立文件通道（rev 33）：公告到了由桥在自己的线程上拨号。工厂与 RunFileClient
  // **共用一份**（MakeFileChannelFactory）—— 两处各写一份的代价是"pin/端口填错的表现
  // 是文件通道连不上"，而两份配置迟早分歧。
  bridge->set_file_channel_factory(MakeFileChannelFactory(config.endpoint, config.tls));
  // 限速只作用于独立文件通道（会话内文件族没有这条入口，而它正是要被替换掉的那条路）。
  bridge->set_rate_limit(config.file_rate_bps);
  bridge->Attach(session, channel, clock);
  // 公告走会话通道（已认证）：收到就交给桥，由它在自己的线程上拨文件通道。
  session.SetFileChannelHandler(
      [bridge](const protocol::FileChannel& announce) { bridge->OnFileChannel(announce); });
}

Status RunFileClient(const ClientConfig& config, transport::Channel& channel, Clock& clock) {
  const Status opened = WaitForSessionOpen(channel, clock, config.timeout_ms);
  if (!IsOk(opened)) {
    return opened;
  }
  if (config.on_session_ready) {
    try {
      config.on_session_ready();
    } catch (...) {
    }
  }

  // 所有出站消息过同一个分级队列：文件块让路给输入，每 8 块让一次视频。
  transport::SendQueue send_queue(channel, clock, transport::SendQueueConfig{});
  PeerSessionConfig session_config;
  session_config.local_role = protocol::Role::Client;
  session_config.auto_active = true;
  PeerSession session(channel, clock, session_config);
  session.SetSendQueue(&send_queue);

  const bool send_requested = !config.send_file.empty();
  const bool recv_requested = !config.recv_dir.empty();
  const std::string recv_dir = config.recv_dir;
  // 事件出口既可能由会话线程回调，也可能由文件通道工作线程回调：完成标志与暂停状态
  // 必须原子化，否则主循环可能永远看不到最后一次更新（或读到半写值）。
  std::atomic<bool> send_done{!send_requested};
  std::atomic<bool> send_ok{false};
  // 暂停诊断（--pause-after / --pause-ms）。0 = 关，产品路径零影响。
  std::uint32_t send_id = FileTransferBridge::kNoTransferId;
  std::atomic<std::uint64_t> pause_started_ms{0};
  std::atomic<bool> pause_finished{false};
  std::atomic<bool> recv_done{!recv_requested};
  std::atomic<bool> recv_ok{false};

  // 桥自己持有一条 SendQueue（与视频/输入共用 Channel，让路策略由它负责）。
  auto bridge = std::make_shared<FileTransferBridge>("host");
  bridge->set_event_sink([&](const FileTransferBridge::Event& event) {
    switch (event.kind) {
      case FileTransferBridge::EventKind::kIncoming:
        HandleIncomingFileOffer(*bridge, event, recv_dir);
        std::fflush(stdout);
        break;
      case FileTransferBridge::EventKind::kProgress:
        std::printf("file_progress id=%u dir=%s bytes=%llu/%llu rate=%llu paused=%d\n",
                    event.id, event.outgoing ? "send" : "recv",
                    static_cast<unsigned long long>(event.transferred),
                    static_cast<unsigned long long>(event.total),
                    static_cast<unsigned long long>(event.rate_bps), event.paused ? 1 : 0);
        std::fflush(stdout);
        if (event.outgoing && config.file_pause_after_bytes != 0 &&
            pause_started_ms.load() == 0 && event.transferred >= config.file_pause_after_bytes) {
          if (bridge->RequestPause(event.id)) {
            pause_started_ms.store(NowMs(clock));
            std::printf("file_pause id=%u bytes=%llu\n", event.id,
                        static_cast<unsigned long long>(event.transferred));
            std::fflush(stdout);
          }
        }
        break;
      case FileTransferBridge::EventKind::kResult:
        LogBridgeResult(event);
        if (event.outgoing) {
          send_ok.store(event.outcome == FileTransferBridge::Outcome::kSent);
          send_done.store(true);
        } else {
          recv_ok.store(event.outcome == FileTransferBridge::Outcome::kReceived);
          recv_done.store(true);
        }
        break;
    }
  });
  AttachFileTransferBridge(bridge, session, channel, clock, config);

  if (send_requested) {
    send_id = RequestSendFileAndLog(*bridge, config.send_file);
  }

  // 文件模式的总预算：默认 15s 的会话超时对 100 MB 太紧（慢盘/弱网都正常超过），
  // 但也不能无限等——5 分钟足够传完 4 GiB 上限内的文件在 100 Mbps 链路上的时间。
  const std::uint64_t budget_ms = std::max<std::uint64_t>(config.timeout_ms, 300000u);
  const std::uint64_t start_ms = NowMs(clock);
  while (true) {
    (void)session.Pump();
    bridge->Pump(FileTransferBridge::kPumpBudgetUs);
    (void)send_queue.Pump();
    const std::uint64_t pause_start = pause_started_ms.load();
    if (pause_start != 0 && !pause_finished.load() &&
        NowMs(clock) - pause_start >= config.file_pause_ms) {
      if (bridge->RequestResume(send_id)) {
        pause_finished.store(true);
        std::printf("file_resume id=%u\n", send_id);
        std::fflush(stdout);
      }
    }
    if (send_done.load() && recv_done.load()) {
      break;
    }
    if (NowMs(clock) - start_ms > budget_ms) {
      std::fprintf(stderr, "client: 文件传输超时（send_done=%d recv_done=%d）\n",
                   send_done.load() ? 1 : 0, recv_done.load() ? 1 : 0);
      bridge->Shutdown("timeout");
      return Status::Timeout;
    }
    // 传输进行中**不睡**：Windows 上 sleep(1ms) 实际是 15.6ms（默认计时器粒度），
    // 而这条链路的节拍就是"一拍搬多少字节" —— 睡一次等于把吞吐压到 64 KB/15.6 ms
    // （实测宿主→客户端因此只有 1.6 MiB/s）。空闲等对端时仍然睡 1 ms，不为等消息烧核。
    if (!bridge->busy() || bridge->waiting_for_file_channel()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  // 收尾：把队列里剩下的字节真的写出去（file_done 就在里面），再返回。
  for (int round = 0; round < 100; ++round) {
    (void)send_queue.Pump();
    (void)channel.Tick(NowMs(clock));
    if (channel.stats().send_queue_bytes == 0 && send_queue.stats().file.queued_messages == 0) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  // 收尾要说"再见"，而不是把 socket 一关了事：这一条 Bye 让宿主立刻收工（不用等通道关闭才发现对端走了），
  // 而 Bye 之后的这段排空是必需的 —— TCP 在接收缓冲还有未读数据时 close 会发 RST，
  // 会把在途的最后几条消息一起冲掉（视频路径踩过同一坑，见 client_runner 的同一个循环）。
  protocol::Bye bye;
  bye.code = "file_done";
  (void)session.SendBye(bye);
  const std::uint64_t bye_ms = NowMs(clock);
  std::vector<std::uint8_t> leftover;
  while (NowMs(clock) - bye_ms < 300) {
    (void)session.Pump();
    (void)send_queue.Pump();
    while (channel.PollMessage(&leftover) == Status::Ok) {
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  bridge->Shutdown("session closed");
  channel.Close();

  const bool ok = (!send_requested || send_ok.load()) && (!recv_requested || recv_ok.load());
  return ok ? Status::Ok : Status::IoError;
}

}  // namespace session
}  // namespace nycdesk
