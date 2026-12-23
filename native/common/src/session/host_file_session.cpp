// 宿主文件互传与剪贴板：会话内文件族、独立文件通道、文件管理器与剪贴板通道的接线与每拍推进。
//
// 从 host_runner.cpp 拆出（NYCD-372）：这一整块只依赖 config/clock/send_queue 与 PeerSession，
// 状态全部归本类所有；拆成独立 TU 之后 host_runner.cpp 只剩会话编排与媒体。

#include "host_file_session.hpp"

#include <atomic>
#include <cstdio>
#include <memory>
#include <string>

namespace nycdesk {
namespace session {
namespace {

FileReceivePolicy MakeFilePolicy(const HostConfig& config) {
  FileReceivePolicy policy;
  policy.enabled = config.allow_file_transfer;
  policy.directory = config.file_recv_dir;
  policy.max_bytes = config.file_max_bytes;
  return policy;
}

}  // namespace

HostFileSession::HostFileSession(const HostConfig& config_in, SteadyClock& clock_in,
                                 transport::SendQueue& send_queue_in)
    : config(config_in),
      clock(clock_in),
      send_queue(send_queue_in),
      file_policy(MakeFilePolicy(config_in)),
      file_receiver(send_queue_in, clock_in, file_policy),
      file_sender(send_queue_in, clock_in),
      file_send_requested(!config_in.send_file.empty()),
      file_send_completion(std::make_shared<FileSendCompletion>()),
      file_browser(config_in.file_browse_root, config_in.allow_file_transfer),
      file_server(config_in.file_channel_server),
      file_manager(config_in.file_browse_root, config_in.allow_file_transfer),
      clipboard_channel(config_in.allow_clipboard ? config_in.clipboard_backend : nullptr) {
  if (file_send_requested) {
    const std::size_t slash = config_in.send_file.find_last_of("/\\");
    send_file_name =
        slash == std::string::npos ? config_in.send_file : config_in.send_file.substr(slash + 1);
  }
}

HostFileSession::~HostFileSession() {
  // 每场会话结束都必须 EndSession：revolve 令牌、关闭本场文件通道连接、清掉捕获会话栈
  // 对象（file_browser）的 resolver，并等 worker 真正离开——否则下一场会 BUSY 或悬垂。
  if (file_channel_session_server != nullptr) {
    file_channel_session_server->EndSession();
  }
}

void HostFileSession::Wire(PeerSession& session) {
  file_receiver.set_progress_handler([this](std::uint64_t received, std::uint64_t /*total*/) {
    LogFileProgress("recv", received, &file_recv_reported);
  });
  file_receiver.set_result_handler([](const FileReceiveResult& result) {
    LogFileReceiveResult(result);
  });

  // 文件管理器（schema_rev 30，NYCD-234）：浏览/下载/上传落点的根。
  // enabled 与文件通道是**同一个开关**：能看见文件名不比"能收文件"更轻，一条通道不该
  // 出现"能传不能看"的半开状态（与 rev 21 的"能发不能收"同一条纪律）。
  // 上传落点的解析器：会话内文件族与独立文件通道**共用同一个**（越界/符号链接跳出的判定
  // 只有一份）。两处各写一份的代价是"同一条路径在两条通道上一个被拒、一个被接受"。
  const FileTransferReceiver::TargetResolver resolve_upload_target =
      [this](const std::string& target_dir, std::string* absolute,
                      protocol::FileRejectReason* reason, std::string* detail) {
        return file_browser.ResolveUploadTarget(target_dir, absolute, reason, detail);
      };
  file_receiver.set_target_resolver(resolve_upload_target);

  // ---- 独立文件通道（schema_rev 33，NYCD-328）----
  //
  // 顺序：先开服务（或拿到壳注入的那一个），再下发令牌。令牌必须由**已认证的会话**下发，
  // 所以这一段只能放在 SRP 之后 —— 它现在就在 SRP 之后（本函数前半段已经跑完握手）。
  if (file_server == nullptr && config.allow_file_transfer && config.file_channel) {
    FileChannelServerConfig file_config;
    file_config.bind_addr = config.bind_addr;
    file_config.port = config.file_port;
    file_config.tls_identity = config.tls_identity;
    file_config.max_bytes = config.file_max_bytes;
    file_config.journal_path = config.file_channel_journal;
    if (IsOk(owned_file_server.Open(file_config))) {
      file_server = &owned_file_server;
    }
  }
  if (config.allow_file_transfer) {
    protocol::FileChannel announce{};
    announce.max_tasks = kFileChannelMaxTasks;
    announce.max_bytes = config.file_max_bytes;
    if (file_server != nullptr && file_server->open()) {
      // 文件通道上的收发结果单独打一行（`file_channel_recv_done` / `file_channel_send_done`）：
      // 与会话内文件族的 `file_recv_done` 分开，才能从日志回答"这份文件到底走了哪条连接"。
      // 格式与失败分支都复用 LogFile*Result（只换前缀）—— 两处各写一份 printf 迟早分歧，
      // 而分歧的表现是"日志里 _done 次数对不上"，正好是 E2E 唯一在看的那个数。
      file_server->set_receive_result_sink([](const FileReceiveResult& result) {
        LogFileReceiveResult(result, "file_channel");
      });
      file_server->set_send_result_sink([completion = file_send_completion,
                                         requested = file_send_requested,
                                         name = send_file_name](const FileSendResult& result) {
        LogFileSendResult(result, "file_channel");
        if (requested && result.name == name) {
          completion->ok.store(result.ok);
          completion->finished.store(true);
        }
      });
      file_channel_session_server = file_server;
      const std::string token = file_server->BeginSession(file_policy, resolve_upload_target);
      if (!token.empty()) {
        announce.available = true;
        announce.port = file_server->port();
        announce.token = token;
        announce.expires_ms = kFileChannelTokenTtlMs;
        file_channel_ready = true;
      } else {
        announce.available = false;
        announce.port = 0;
        announce.expires_ms = 0;
        announce.reason = "token generation failed";
      }
    } else {
      announce.available = false;
      announce.port = 0;
      announce.expires_ms = 0;
      announce.reason = "file channel listener unavailable";
    }
    (void)session.SendFileChannel(announce);
    // 证据行：文件通道到底开没开、在哪个端口，必须能在宿主日志里对上。
    // 令牌**不进日志**（它是这条新监听面的唯一门槛）。
    if (file_channel_ready) {
      std::printf("file_channel=ready port=%u max_tasks=%u\n",
                  static_cast<unsigned>(announce.port),
                  static_cast<unsigned>(announce.max_tasks));
    } else {
      std::printf("file_channel=unavailable reason=%s\n", announce.reason.c_str());
    }
    std::fflush(stdout);
  }
  // 每次浏览请求一行：界面上的"列不出来 / 点下载没反应"必须能在宿主日志里对上原因
  // （越界、不存在、没开通道、窗口被占）。成功时的列目录不打 —— 翻页会把它刷成噪声，
  // 而成功的证据在客户端的列表里。
  const auto log_browse = [](const char* kind, const std::string& path,
                             const std::string& result, const std::string& detail) {
    std::printf("file_browse kind=%s path=%s result=%s detail=%s\n", kind, path.c_str(),
                result.c_str(), detail.c_str());
    std::fflush(stdout);
  };
  session.SetFileListHandler(
      [this, &log_browse](const protocol::FileList& request,
                                   protocol::FileList* response) {
        file_browser.OnList(request, response);
        if (!response->error_code.empty()) {
          log_browse("list", request.path, response->error_code, response->message);
        }
      });
  session.SetFileGetHandler(
      [this, &log_browse](const protocol::FileGet& request, protocol::FileGet* response) {
        std::string absolute;
        if (!file_browser.OnGet(request, response, &absolute)) {
          log_browse("get", request.path, response->error_code, response->message);
          return;
        }
        // 独立文件通道已连上：字节走那条连接（画面/输入不受影响），这里只投递请求。
        // 没连上（老主控端、或文件通道还没建起来）就退回会话内文件族 —— 功能仍然可用，
        // 只是与画面共用一条链路。
        if (file_channel_ready && file_server != nullptr && file_server->connected()) {
          if (file_server->RequestSend(absolute, request.offset)) {
            log_browse("get", request.path, "ok", "file_channel");
            return;
          }
        }
        if (file_sender.active()) {
          // 窗口信用是整条通道的：同一时刻只能有一份在传（排队反而更慢，界面也只有一行进度）。
          response->error_code =
              std::string(protocol::ErrorCodeName(protocol::ErrorCode::FileBusy));
          response->message = "another transfer is already active";
          log_browse("get", request.path, response->error_code, response->message);
          return;
        }
        const Status offered =
            file_sender.Offer(absolute, FileDirection::HostToClient, request.offset);
        if (!IsOk(offered)) {
          response->error_code = std::string(
              protocol::ErrorCodeName(offered == Status::NotFound
                                          ? protocol::ErrorCode::FileNotFound
                                      : offered == Status::AccessDenied
                                          ? protocol::ErrorCode::FileAccessDenied
                                      : offered == Status::Busy ? protocol::ErrorCode::FileBusy
                                                                : protocol::ErrorCode::Internal));
          response->message = std::string("cannot read this file: ") + StatusName(offered);
          log_browse("get", request.path, response->error_code, response->message);
          return;
        }
        log_browse("get", request.path, "ok", "");
      });
  // 文件管理器的写操作（schema_rev 31，NYCD-264）：与 file_browser 同一个根、同一个开关。
  // 能看见目录却删不掉，或能删却不用同一个边界，都是把"管理"拆成两套权限事实。
  session.SetFileMkdirHandler(
      [this, &log_browse](const protocol::FileMkdir& request,
                                   protocol::FileMkdir* response) {
        file_manager.OnMkdir(request, response);
        if (!response->ok) {
          log_browse("mkdir", request.path, response->error_code, response->message);
        }
      });
  session.SetFileDeleteHandler(
      [this, &log_browse](const protocol::FileDelete& request,
                                   protocol::FileDelete* response) {
        file_manager.OnDelete(request, response);
        if (!response->ok) {
          log_browse("delete", request.path, response->error_code, response->message);
        }
      });
  session.SetFileMoveHandler(
      [this, &log_browse](const protocol::FileMove& request,
                                   protocol::FileMove* response) {
        file_manager.OnMove(request, response);
        if (!response->ok) {
          log_browse("move", request.from + " -> " + request.to, response->error_code,
                     response->message);
        }
      });
  session.SetFileRenameHandler(
      [this, &log_browse](const protocol::FileRename& request,
                                   protocol::FileRename* response) {
        file_manager.OnRename(request, response);
        if (!response->ok) {
          log_browse("rename", request.path, response->error_code, response->message);
        }
      });
  session.SetFileStatHandler(
      [this](const protocol::FileStat& request, protocol::FileStat* response) {
        file_manager.OnStat(request, response);
      });
  session.SetFileCopyStartHandler(
      [this, &log_browse](const protocol::FileCopyStart& request,
                                   protocol::FileCopyStart* response) {
        file_manager.OnCopyStart(request, response);
        if (!response->ok) {
          log_browse("copy", request.dest_dir, response->error_code, response->message);
        }
      });
  file_sender.set_progress_handler([this](std::uint64_t sent, std::uint64_t /*total*/) {
    LogFileProgress("send", sent, &file_send_reported);
  });
  file_sender.set_result_handler([completion = file_send_completion,
                                  requested = file_send_requested,
                                  name = send_file_name](const FileSendResult& result) {
    LogFileSendResult(result);
    if (requested && result.name == name) {
      completion->ok.store(result.ok);
      completion->finished.store(true);
    }
  });

  WireFileTransferHandlers(session, file_sender, file_receiver);

  // ---- 剪贴板（schema_rev 34，NYCD-328 阶段二）----
  //
  // 延迟渲染：通知只带格式，内容在对端 clipboard_get 时才读。所以这里没有"推送内容"
  // 的路径 —— 唯一的出口是 OnGet 里按块调 send_sink。
  //
  // 后端为空（Linux 本版）时仍然接线：收到对端通知照常记下（界面能显示"远端有内容"），
  // 但本端读不出内容时如实回 CLIPBOARD_UNAVAILABLE。**不**因为后端缺失就把整族消息关掉 ——
  // 那会让主控端看到"对端不支持剪贴板"，而事实是"对端能看不能给"。
  if (config.allow_clipboard) {
    clipboard_channel.set_notice_sink([&session](const protocol::Clipboard& notice) {
      (void)session.SendClipboard(notice);
    });
    clipboard_channel.set_send_sink([&session](const protocol::ClipboardData& data) {
      (void)session.SendClipboardData(data);
    });
    // 收到主控端发来的内容 = 主控端用户点了"粘贴到被控端"。写本机剪贴板并打一行证据：
    // "点了没反应"与"写了但用户没找到"必须能从日志区分开。
    clipboard_channel.set_data_sink([this](const protocol::ClipboardData& data) {
      const Status applied = clipboard_channel.ApplyRemote(data);
      std::printf("clipboard_data format=%.*s total=%u err=%s\n",
                  static_cast<int>(protocol::ClipboardFormatName(data.format).size()),
                  protocol::ClipboardFormatName(data.format).data(),
                  static_cast<unsigned>(data.total), data.error_code.c_str());
      std::printf("clipboard_apply format=%s ok=%d detail=%s\n",
                  std::string(protocol::ClipboardFormatName(data.format)).c_str(),
                  IsOk(applied) ? 1 : 0,
                  data.error_code.empty() ? StatusName(applied) : data.error_code.c_str());
      std::fflush(stdout);
      clipboard_pull_finished = true;
      clipboard_pull_ok = IsOk(applied);
    });
    // 剪贴板里的文件走浏览根相对路径：越界判定只有 FileBrowser 一份。
    clipboard_channel.set_path_mapper(
        [this](const std::string& absolute, std::string* relative) {
          return BrowseRelativeOf(file_browser.root(), absolute, relative);
        });
    session.SetClipboardHandler([this](const protocol::Clipboard& notice) {
      clipboard_channel.OnNotice(notice);
      std::string formats;
      for (const protocol::ClipboardFormat format : notice.formats) {
        if (!formats.empty()) {
          formats += ",";
        }
        formats.append(protocol::ClipboardFormatName(format));
      }
      std::printf("clipboard_notice seq=%u formats=[%s]\n",
                  static_cast<unsigned>(notice.seq), formats.c_str());
      std::fflush(stdout);
    });
    session.SetClipboardGetHandler([this](const protocol::ClipboardGet& request) {
      clipboard_channel.OnGet(request);
    });
    session.SetClipboardDataHandler([this](const protocol::ClipboardData& data) {
      clipboard_channel.OnData(data);
    });
    // 证据行：剪贴板到底开没开、后端在不在。**不**打内容（剪贴板里可能是密码）。
    std::printf("clipboard=%s backend=%s\n",
                config.clipboard_backend != nullptr ? "enabled" : "enabled_no_backend",
                config.clipboard_backend != nullptr ? "native" : "none");
    std::fflush(stdout);
  } else {
    std::printf("clipboard=disabled\n");
    std::fflush(stdout);
  }

  // 证据行：宿主对文件通道的态度必须是可查的，而不是"看代码才知道默认拒绝"。
  // browse_root 一并打出来：越界被拒时，第一个要回答的问题就是"根到底在哪"。
  std::printf("file_transfer=%s recv_dir=%s send_file=%s browse_root=%s\n",
              config.allow_file_transfer ? "enabled" : "disabled",
              config.file_recv_dir.c_str(), config.send_file.c_str(),
              config.file_browse_root.c_str());
  std::fflush(stdout);
}

void HostFileSession::Pump(PeerSession& session, transport::Channel& channel) {
    if (file_send_requested && !file_offer_sent &&
        channel.state() == transport::ChannelState::Open) {
      // 独立文件通道已连上：字节走那条连接（与 file_get 的落点同一条判断）。
      //
      // 两件事必须同时做，否则通道建好了却一次都没用上（NYCD-328 的 E2E 正是这么假绿过）：
      //   ① 通道连上就走它；
      //   ② 通道还没连上时先等一瞬（主控端要拨号），不能第一拍就落回会话内。
      const std::uint64_t send_now_ms = NowMs(clock);
      if (file_send_grace_ms == 0) {
        file_send_grace_ms = send_now_ms;
      }
      const bool channel_ready =
          file_channel_ready && file_server != nullptr && file_server->connected();
      // 宽限 1 秒：通道永远不来（老主控端 / 中继模式）时照常退回，不让用户一直等。
      const bool grace_over = send_now_ms - file_send_grace_ms >= 1000u;
      if (!channel_ready && !grace_over) {
        // 还在拨号：这一拍什么都不做，下一拍再看。
      } else if (channel_ready && file_server->RequestSend(config.send_file, 0)) {
        file_offer_sent = true;
        std::printf("file_offer name=%s direction=host_to_client via=file_channel\n",
                    config.send_file.c_str());
        std::fflush(stdout);
      } else {
        const Status offered = file_sender.Offer(config.send_file, FileDirection::HostToClient);
        if (IsOk(offered)) {
          file_offer_sent = true;
          std::printf("file_offer name=%s direction=host_to_client\n",
                      file_sender.name().c_str());
          std::fflush(stdout);
        } else if (offered != Status::Busy) {
          // 打不开/读不了：立刻定性失败，不要每拍重试同一个坏路径。
          std::fprintf(stderr, "host: --send-file 无法发送 %s（%s）\n",
                       config.send_file.c_str(), StatusName(offered));
          file_offer_sent = true;
          file_send_completion->ok.store(false);
          file_send_completion->finished.store(true);
        }
      }
    }
    (void)file_sender.Pump();
    // 剪贴板：本端序号变了就推一条通知（节流在 Poll 里，250ms 一次纯读）。
    if (config.allow_clipboard) {
      (void)clipboard_channel.Poll(NowMs(clock));
      // --pull-clipboard：收到对端通知后拉一次内容写进本机剪贴板（与 --send-file 同一条
      // CLI 口径：做完就收工）。放在会话线程的循环里，与 OnNotice 同一线程访问 channel。
      if (config.pull_clipboard && !clipboard_pull_requested && clipboard_channel.has_remote()) {
        protocol::ClipboardGet request{};
        if (clipboard_channel.BuildPasteRequest(&request)) {
          const Status sent = session.SendClipboardGet(request);
          clipboard_pull_requested = true;
          if (IsOk(sent)) {
            std::printf("clipboard_get sent seq=%u format=%.*s\n",
                        static_cast<unsigned>(request.seq),
                        static_cast<int>(protocol::ClipboardFormatName(request.format).size()),
                        protocol::ClipboardFormatName(request.format).data());
          } else {
            std::printf("clipboard_get failed seq=%u format=%.*s status=%s\n",
                        static_cast<unsigned>(request.seq),
                        static_cast<int>(protocol::ClipboardFormatName(request.format).size()),
                        protocol::ClipboardFormatName(request.format).data(),
                        StatusName(sent));
            clipboard_pull_finished = true;
            clipboard_pull_ok = false;
          }
          std::fflush(stdout);
        } else if (clipboard_pull_skipped_seq != clipboard_channel.remote().seq) {
          clipboard_pull_skipped_seq = clipboard_channel.remote().seq;
          std::printf("clipboard_pull skipped reason=no_supported_format seq=%u\n",
                      static_cast<unsigned>(clipboard_channel.remote().seq));
          std::fflush(stdout);
        }
      }
    }
    // 复制按拍推进：每拍最多 2ms / 4MB（见 FileManager::PumpCopy 的两个上限）。
    // 事件只入发送队列，真正写 socket 由下面的 send_queue.Pump 统一做。
    file_manager.PumpCopy(
        NowMs(clock), 2000,
        [&session](const protocol::FileCopyProgress& progress) {
          (void)session.SendFileCopyProgress(progress);
        },
        [&session](const protocol::FileCopyDone& done) {
          (void)session.SendFileCopyDone(done);
        });
}

bool HostFileSession::ShouldBreak() const {
  if (file_send_requested && file_send_completion->finished.load()) {
    // --send-file 的 CLI 口径：这一份文件传完（成功或失败）就收工。常驻宿主不会走这里。
    return true;
  }
  if (config.pull_clipboard && clipboard_pull_finished) {
    // --pull-clipboard 的 CLI 口径：这一份拉完（成功或失败）就收工。常驻宿主不会走这里。
    return true;
  }
  return false;
}

void HostFileSession::CancelCopies(PeerSession& session) {
  // 会话要结束了：在途复制不能留着文件句柄与半截目标文件。已完成条目保留，收尾那条
  // done 如实带 partial；对端断开时它可能已经收不到，所以这一步只是资源与磁盘的清理。
  file_manager.CancelCopy(
      [&session](const protocol::FileCopyProgress& progress) {
        (void)session.SendFileCopyProgress(progress);
      },
      [&session](const protocol::FileCopyDone& done) {
        (void)session.SendFileCopyDone(done);
      },
      NowMs(clock));
}

void HostFileSession::LogSummary() {
  if (file_send_requested) {
    // 两个方向的数字分开打：e2e 要能一眼看出"发出去多少 / 收下来多少"。
    const FileSendStats& out = file_sender.stats();
    const FileRecvStats& in = file_receiver.stats();
    // 宿主这一路只发不收。
    LogFileTransferSummary(file_send_completion->ok.load(), true, out, in);
  }
}

Status HostFileSession::ExitStatus() const {
  if (file_send_requested && !file_send_completion->ok.load()) {
    return Status::IoError;  // 文件没发成功：退出码必须与"正常收工"分开
  }
  if (config.pull_clipboard && !clipboard_pull_ok) {
    return Status::IoError;  // 剪贴板没拉成功：退出码必须与"正常收工"分开
  }
  return Status::Ok;
}

}  // namespace session
}  // namespace nycdesk
