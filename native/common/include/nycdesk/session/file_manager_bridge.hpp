// 主控端的文件管理请求桥（schema_rev 31，NYCD-264）。
//
// 为什么需要这一层：UI 线程不能直接调 PeerSession（发送队列归会话线程），而 FFI 又不能
// 把协议结构体搬出去（三端各写一份字段就会漂）。所以：
//   * UI 线程只入队（Request*），Pump 在会话线程真正编码发送；
//   * 应答/进度/结束以**生成 codec 的 JSON** 交出，FFI 原样带出去，Dart 用同一份生成 codec 解。
// 这条边界让"哪条消息长什么样"仍然只有 protocol.toml 一个真源。

#ifndef NYCDESK_SESSION_FILE_MANAGER_BRIDGE_HPP_
#define NYCDESK_SESSION_FILE_MANAGER_BRIDGE_HPP_

#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {
namespace session {

class PeerSession;

class FileManagerBridge {
 public:
  enum class EventKind : std::uint8_t {
    kList = 0,
    kMkdir = 1,
    kDelete = 2,
    kMove = 3,
    kRename = 4,
    kStat = 5,
    kCopyStart = 6,
    kCopyProgress = 7,
    kCopyDone = 8,
  };

  struct Event {
    EventKind kind{EventKind::kList};
    std::string json;  // 生成 codec 编码后的整条消息（Dart 侧按 kind 解码）
  };

  explicit FileManagerBridge(std::string peer_label);
  ~FileManagerBridge();

  FileManagerBridge(const FileManagerBridge&) = delete;
  FileManagerBridge& operator=(const FileManagerBridge&) = delete;

  void set_event_sink(std::function<void(const Event&)> sink);
  // 会话线程：接上 PeerSession 的应答/进度/结束回调。
  void Attach(PeerSession& session);
  // 会话线程：把排队的请求发出去（每拍一次）。
  void Pump();
  // 会话线程：会话结束时清空队列。
  void Shutdown(std::string_view reason);

  // ---- UI 线程（只入队）----
  bool RequestList(std::string path, std::string page_token);
  bool RequestMkdir(std::string path, bool parents);
  bool RequestDelete(std::string path, bool recursive);
  bool RequestMove(std::string from, std::string to);
  bool RequestRename(std::string path, std::string name);
  bool RequestStat(std::vector<std::string> paths);
  bool RequestCopy(std::string copy_id, std::vector<std::string> sources,
                   std::string dest_dir, bool recursive,
                   protocol::FileConflictPolicy conflict);

 private:
  enum class RequestKind : std::uint8_t {
    kList,
    kMkdir,
    kDelete,
    kMove,
    kRename,
    kStat,
    kCopy,
  };
  struct Request {
    RequestKind kind{RequestKind::kList};
    std::string a;
    std::string b;
    std::vector<std::string> paths;
    bool flag{false};
    protocol::FileConflictPolicy conflict{protocol::FileConflictPolicy::Fail};
  };

  void Emit(EventKind kind, const std::string& json);
  bool Enqueue(Request request);

  std::string peer_label_;
  mutable std::mutex mutex_;
  std::function<void(const Event&)> sink_;
  std::deque<Request> requests_;
  PeerSession* session_{nullptr};
  bool shutdown_{false};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_FILE_MANAGER_BRIDGE_HPP_
