// 主控端文件管理请求桥的实现。设计口径见头文件。

#include "nycdesk/session/file_manager_bridge.hpp"

#include <utility>

#include "nycdesk/protocol_codec_gen.hpp"
#include "nycdesk/session/peer_session.hpp"

namespace nycdesk {
namespace session {

FileManagerBridge::FileManagerBridge(std::string peer_label)
    : peer_label_(std::move(peer_label)) {}

FileManagerBridge::~FileManagerBridge() = default;

void FileManagerBridge::set_event_sink(std::function<void(const Event&)> sink) {
  std::lock_guard<std::mutex> guard(mutex_);
  sink_ = std::move(sink);
}

void FileManagerBridge::Emit(EventKind kind, const std::string& json) {
  std::function<void(const Event&)> sink;
  {
    std::lock_guard<std::mutex> guard(mutex_);
    sink = sink_;
  }
  if (sink) {
    Event event{};
    event.kind = kind;
    event.json = json;
    try {
      sink(event);
    } catch (...) {
    }
  }
}

void FileManagerBridge::Attach(PeerSession& session) {
  session_ = &session;
  // 每个应答都编码成 JSON 交出去：FFI 不需要认识协议结构体，Dart 侧用生成 codec 解。
  session.SetFileListResponseHandler(
      [this](const protocol::FileList& message) { Emit(EventKind::kList, protocol::EncodeFileList(message)); });
  session.SetFileMkdirResponseHandler(
      [this](const protocol::FileMkdir& message) { Emit(EventKind::kMkdir, protocol::EncodeFileMkdir(message)); });
  session.SetFileDeleteResponseHandler(
      [this](const protocol::FileDelete& message) { Emit(EventKind::kDelete, protocol::EncodeFileDelete(message)); });
  session.SetFileMoveResponseHandler(
      [this](const protocol::FileMove& message) { Emit(EventKind::kMove, protocol::EncodeFileMove(message)); });
  session.SetFileRenameResponseHandler(
      [this](const protocol::FileRename& message) { Emit(EventKind::kRename, protocol::EncodeFileRename(message)); });
  session.SetFileStatResponseHandler(
      [this](const protocol::FileStat& message) { Emit(EventKind::kStat, protocol::EncodeFileStat(message)); });
  session.SetFileCopyStartResponseHandler([this](const protocol::FileCopyStart& message) {
    Emit(EventKind::kCopyStart, protocol::EncodeFileCopyStart(message));
  });
  session.SetFileCopyProgressHandler([this](const protocol::FileCopyProgress& message) {
    Emit(EventKind::kCopyProgress, protocol::EncodeFileCopyProgress(message));
  });
  session.SetFileCopyDoneHandler([this](const protocol::FileCopyDone& message) {
    Emit(EventKind::kCopyDone, protocol::EncodeFileCopyDone(message));
  });
}

bool FileManagerBridge::Enqueue(Request request) {
  std::lock_guard<std::mutex> guard(mutex_);
  if (shutdown_ || session_ == nullptr) {
    return false;
  }
  requests_.push_back(std::move(request));
  return true;
}

void FileManagerBridge::Pump() {
  if (session_ == nullptr) {
    return;
  }
  std::deque<Request> pending;
  {
    std::lock_guard<std::mutex> guard(mutex_);
    pending.swap(requests_);
  }
  for (const Request& request : pending) {
    switch (request.kind) {
      case RequestKind::kList: {
        protocol::FileList message{};
        message.path = request.a.empty() ? "." : request.a;
        message.page_token = request.b;
        message.reply = false;
        (void)session_->SendFileList(message);
        break;
      }
      case RequestKind::kMkdir: {
        protocol::FileMkdir message{};
        message.path = request.a;
        message.parents = request.flag;
        message.reply = false;
        (void)session_->SendFileMkdir(message);
        break;
      }
      case RequestKind::kDelete: {
        protocol::FileDelete message{};
        message.path = request.a;
        message.recursive = request.flag;
        message.permanent = true;
        message.reply = false;
        (void)session_->SendFileDelete(message);
        break;
      }
      case RequestKind::kMove: {
        protocol::FileMove message{};
        message.from = request.a;
        message.to = request.b;
        message.reply = false;
        (void)session_->SendFileMove(message);
        break;
      }
      case RequestKind::kRename: {
        protocol::FileRename message{};
        message.path = request.a;
        message.name = request.b;
        message.reply = false;
        (void)session_->SendFileRename(message);
        break;
      }
      case RequestKind::kStat: {
        protocol::FileStat message{};
        message.paths = request.paths;
        message.reply = false;
        (void)session_->SendFileStat(message);
        break;
      }
      case RequestKind::kCopy: {
        protocol::FileCopyStart message{};
        message.copy_id = request.a;
        message.sources = request.paths;
        message.dest_dir = request.b;
        message.recursive = request.flag;
        message.conflict = request.conflict;
        message.reply = false;
        (void)session_->SendFileCopyStart(message);
        break;
      }
    }
  }
}

void FileManagerBridge::Shutdown(std::string_view reason) {
  (void)reason;
  std::lock_guard<std::mutex> guard(mutex_);
  shutdown_ = true;
  requests_.clear();
  session_ = nullptr;
}

bool FileManagerBridge::RequestList(std::string path, std::string page_token) {
  Request request{};
  request.kind = RequestKind::kList;
  request.a = std::move(path);
  request.b = std::move(page_token);
  return Enqueue(std::move(request));
}

bool FileManagerBridge::RequestMkdir(std::string path, bool parents) {
  Request request{};
  request.kind = RequestKind::kMkdir;
  request.a = std::move(path);
  request.flag = parents;
  return Enqueue(std::move(request));
}

bool FileManagerBridge::RequestDelete(std::string path, bool recursive) {
  Request request{};
  request.kind = RequestKind::kDelete;
  request.a = std::move(path);
  request.flag = recursive;
  return Enqueue(std::move(request));
}

bool FileManagerBridge::RequestMove(std::string from, std::string to) {
  Request request{};
  request.kind = RequestKind::kMove;
  request.a = std::move(from);
  request.b = std::move(to);
  return Enqueue(std::move(request));
}

bool FileManagerBridge::RequestRename(std::string path, std::string name) {
  Request request{};
  request.kind = RequestKind::kRename;
  request.a = std::move(path);
  request.b = std::move(name);
  return Enqueue(std::move(request));
}

bool FileManagerBridge::RequestStat(std::vector<std::string> paths) {
  Request request{};
  request.kind = RequestKind::kStat;
  request.paths = std::move(paths);
  return Enqueue(std::move(request));
}

bool FileManagerBridge::RequestCopy(std::string copy_id, std::vector<std::string> sources,
                                    std::string dest_dir, bool recursive,
                                    protocol::FileConflictPolicy conflict) {
  Request request{};
  request.kind = RequestKind::kCopy;
  request.a = std::move(copy_id);
  request.b = std::move(dest_dir);
  request.paths = std::move(sources);
  request.flag = recursive;
  request.conflict = conflict;
  return Enqueue(std::move(request));
}

}  // namespace session
}  // namespace nycdesk
