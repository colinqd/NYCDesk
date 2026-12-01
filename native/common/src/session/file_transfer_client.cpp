// 主控端的文件互传会话循环（--send-file / --recv-dir）。
//
// 为什么单独一个 TU 而不是塞进 client_runner.cpp：那个文件已经 950 行，而这条路径与视频
// 接收/回声是互斥的三种模式之一；分开之后"文件模式"的终止条件（发完/收完）只在一处可读。
//
// 语义（也是 e2e 的口径）：
//   * --send-file：把这一份文件发给宿主，发完（成功或失败）即退出；
//   * --recv-dir：等宿主发来文件，接到第一份并校验成功即退出；
//   * 两个都给：两个条件都满足才退出（双向同时传）。
// 这不是常驻 UI 的行为——常驻由将来的 FFI/UI 层持有 SendQueue 与两个状态机自己驱动。

#include <algorithm>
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

}  // namespace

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
  session_config.grant_required = false;
  PeerSession session(channel, clock, session_config);
  session.SetSendQueue(&send_queue);

  FileReceivePolicy receive_policy;
  receive_policy.enabled = !config.recv_dir.empty();
  receive_policy.directory = config.recv_dir;
  receive_policy.max_bytes = config.file_max_bytes;
  FileTransferReceiver receiver(send_queue, clock, receive_policy);
  FileTransferSender sender(send_queue, clock);

  const bool send_requested = !config.send_file.empty();
  const bool recv_requested = !config.recv_dir.empty();
  bool send_done = false;
  bool send_ok = false;
  bool recv_done = false;
  bool recv_ok = false;
  std::uint64_t send_reported = 0;
  std::uint64_t recv_reported = 0;

  receiver.set_progress_handler([&](std::uint64_t done, std::uint64_t /*total*/) {
    LogFileProgress("recv", done, &recv_reported);
  });
  receiver.set_result_handler([&](const FileReceiveResult& result) {
    recv_done = true;
    recv_ok = result.ok;
    LogFileReceiveResult(result);
  });

  sender.set_progress_handler([&](std::uint64_t done, std::uint64_t /*total*/) {
    LogFileProgress("send", done, &send_reported);
  });
  sender.set_result_handler([&](const FileSendResult& result) {
    send_done = true;
    send_ok = result.ok;
    LogFileSendResult(result);
  });

  WireFileTransferHandlers(session, sender, receiver);

  // 文件模式的总预算：默认 15s 的会话超时对 100 MB 太紧（慢盘/弱网都正常超过），
  // 但也不能无限等——5 分钟足够传完 4 GiB 上限内的文件在 100 Mbps 链路上的时间。
  const std::uint64_t budget_ms = std::max<std::uint64_t>(config.timeout_ms, 300000u);
  const std::uint64_t start_ms = NowMs(clock);
  bool offer_sent = !send_requested;
  std::uint64_t debug_loops = 0;
  std::uint64_t debug_pump_us = 0;
  std::uint64_t debug_send_us = 0;
  std::uint64_t debug_queue_us = 0;
  while (true) {
    const std::uint64_t debug_t0 = clock.NowUs();
    (void)session.Pump();
    debug_pump_us += clock.NowUs() - debug_t0;
    if (send_requested && !offer_sent && channel.state() == transport::ChannelState::Open) {
      const Status offered = sender.Offer(config.send_file, FileDirection::ClientToHost);
      if (IsOk(offered)) {
        offer_sent = true;
        std::printf("file_offer name=%s direction=client_to_host\n", sender.name().c_str());
        std::fflush(stdout);
      } else if (offered != Status::Busy) {
        std::fprintf(stderr, "client: --send-file 无法发送 %s（%s）\n", config.send_file.c_str(),
                     StatusName(offered));
        send_done = true;
        send_ok = false;
        offer_sent = true;
      }
    }
    const std::uint64_t debug_t1 = clock.NowUs();
    (void)sender.Pump();
    debug_send_us += clock.NowUs() - debug_t1;
    const std::uint64_t debug_t2 = clock.NowUs();
    (void)send_queue.Pump();
    debug_queue_us += clock.NowUs() - debug_t2;
    const bool send_finished = !send_requested || send_done;
    const bool recv_finished = !recv_requested || recv_done;
    if (send_finished && recv_finished) {
      break;
    }
    if (NowMs(clock) - start_ms > budget_ms) {
      std::fprintf(stderr, "client: 文件传输超时（send_done=%d recv_done=%d）\n", send_done ? 1 : 0,
                   recv_done ? 1 : 0);
      return Status::Timeout;
    }
    // 传输进行中**不睡**：Windows 上 sleep(1ms) 实际是 15.6ms（默认计时器粒度），
    // 而这条链路的节拍就是"一拍搬多少字节" —— 睡一次等于把吞吐压到 64 KB/15.6 ms
    // （实测宿主→客户端因此只有 1.6 MiB/s）。空闲等对端时仍然睡 1 ms，不为等消息烧核。
    if (!sender.active() && !receiver.active()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ++debug_loops;
  }
  std::fprintf(stderr, "DEBUGLOOP loops=%llu pump_ms=%llu send_ms=%llu queue_ms=%llu recv_chunks=%llu\n",
               static_cast<unsigned long long>(debug_loops),
               static_cast<unsigned long long>(debug_pump_us / 1000u),
               static_cast<unsigned long long>(debug_send_us / 1000u),
               static_cast<unsigned long long>(debug_queue_us / 1000u),
               static_cast<unsigned long long>(receiver.stats().chunks));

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
  channel.Close();

  const FileSendStats& out = sender.stats();
  const FileRecvStats& in = receiver.stats();
  std::printf(
      "file_transfer_result send_ok=%d send_chunks=%llu send_bytes=%llu recv_ok=%d "
      "recv_files=%llu recv_chunks=%llu recv_bytes=%llu recv_resumed=%llu "
      "send_rounds=%llu send_pumps=%llu send_busy_ms=%llu recv_accepts=%llu recv_write_ms=%llu "
      "recv_chunk_gap_ms=%llu"
      "recv_verify_ms=%llu\n",
      send_ok ? 1 : 0, static_cast<unsigned long long>(out.chunks_sent),
      static_cast<unsigned long long>(out.bytes_sent), recv_ok ? 1 : 0,
      static_cast<unsigned long long>(in.accepted), static_cast<unsigned long long>(in.chunks),
      static_cast<unsigned long long>(in.bytes), static_cast<unsigned long long>(in.resumed),
      static_cast<unsigned long long>(out.credit_rounds),
      static_cast<unsigned long long>(out.pumps),
      static_cast<unsigned long long>(out.busy_us / 1000u),
      static_cast<unsigned long long>(in.accepts_sent),
      static_cast<unsigned long long>(in.write_us / 1000u),
      static_cast<unsigned long long>(in.verify_us / 1000u),
      static_cast<unsigned long long>(
          in.chunks > 1 ? (in.chunk_gap_us_sum / (in.chunks - 1)) / 1000u : 0u));
  std::fflush(stdout);

  const bool ok = (!send_requested || send_ok) && (!recv_requested || recv_ok);
  return ok ? Status::Ok : Status::IoError;
}

}  // namespace session
}  // namespace nycdesk
