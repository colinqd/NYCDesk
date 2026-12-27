// 宿主文件互传与剪贴板：会话内文件族、独立文件通道、文件管理器与剪贴板通道的接线与每拍推进。
//
// 从 host_runner.cpp 拆出（NYCD-372）：这一整块只依赖 config/clock/send_queue 与 PeerSession，
// 状态全部归本类所有；拆成独立 TU 之后 host_runner.cpp 只剩会话编排与媒体。

#ifndef NYCDESK_SESSION_HOST_FILE_SESSION_HPP_
#define NYCDESK_SESSION_HOST_FILE_SESSION_HPP_

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/session/clipboard_channel.hpp"
#include "nycdesk/session/file_browse.hpp"
#include "nycdesk/session/file_channel.hpp"
#include "nycdesk/session/file_manager.hpp"
#include "nycdesk/session/file_transfer.hpp"
#include "nycdesk/session/host_runner.hpp"
#include "nycdesk/session/peer_session.hpp"
#include "nycdesk/transport/net.hpp"
#include "nycdesk/transport/send_queue.hpp"

#include "host_runner_internal.hpp"

namespace nycdesk {
namespace session {

class HostFileSession {
 public:
  HostFileSession(const HostConfig& config_in, SteadyClock& clock_in,
                  transport::SendQueue& send_queue_in);
  ~HostFileSession();
  HostFileSession(const HostFileSession&) = delete;
  HostFileSession& operator=(const HostFileSession&) = delete;

  void Wire(PeerSession& session);
  void Pump(PeerSession& session, transport::Channel& channel);
  // 文件管理器有在途复制（PumpCopy 还没收口）。宿主循环据此禁用空闲睡眠：空闲态
  // 15.6ms 一拍、每拍只给 2ms 预算，复制占空比会掉到 ~12.8%（PR-2 复核 medium 3）。
  bool CopyActive() const noexcept { return file_manager.copy_active(); }
  bool ShouldBreak() const;
  void CancelCopies(PeerSession& session);
  void LogSummary();
  Status ExitStatus() const;

 private:
  // --send-file 的结局可能在会话线程（file_sender）或文件通道工作线程上产生，
  // 用共享原子状态收口，会话线程只读它决定何时退出与退出码。
  struct FileSendCompletion {
    std::atomic<bool> finished{false};
    std::atomic<bool> ok{false};
  };

  const HostConfig& config;
  SteadyClock& clock;
  transport::SendQueue& send_queue;

  FileReceivePolicy file_policy;
  FileTransferReceiver file_receiver;
  std::uint64_t file_recv_reported{0};
  FileTransferSender file_sender;
  const bool file_send_requested;
  std::shared_ptr<FileSendCompletion> file_send_completion;
  std::string send_file_name;
  FileBrowser file_browser;
  FileChannelServer owned_file_server;
  FileChannelServer* file_server{nullptr};
  FileChannelServer* file_channel_session_server{nullptr};
  bool file_channel_ready{false};
  FileManager file_manager;
  bool file_offer_sent{false};
  // --send-file 的公告宽限起点（0 = 还没开始计）。与客户端
  // FileTransferBridge::kFileChannelAnnounceGraceMs 同一条理由：通道 ready 之后主控端
  // 还要拨号，而这一行就在循环第一拍 —— 不等的话 --send-file 永远走会话内文件族。
  std::uint64_t file_send_grace_ms{0};
  std::uint64_t file_send_reported{0};
  ClipboardChannel clipboard_channel;
  // --pull-clipboard 的一次性状态：收到对端通知 → 发 clipboard_get → 收到内容写本机剪贴板
  // → 收工（与 --send-file 同一条 CLI 口径）。只在会话线程上读写，不跨线程。
  bool clipboard_pull_requested{false};
  bool clipboard_pull_finished{false};
  bool clipboard_pull_ok{false};
  std::uint32_t clipboard_pull_skipped_seq{0};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_HOST_FILE_SESSION_HPP_
