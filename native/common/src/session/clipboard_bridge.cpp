// 主控端剪贴板桥（schema_rev 34，NYCD-328 阶段二）。设计理由见头文件。

#include "nycdesk/session/clipboard_bridge.hpp"

#include <cstdio>

namespace nycdesk {
namespace session {

ClipboardBridge::ClipboardBridge(std::string peer_label)
    : peer_label_(std::move(peer_label)), channel_(nullptr) {}

ClipboardBridge::~ClipboardBridge() = default;

std::uint32_t ClipboardBridge::FormatBit(protocol::ClipboardFormat format) {
  // 位序与枚举值一致（Text=0 / Png=1 / Dib=2 / Files=3）。用枚举值当位号而不是另编一套：
  // 两套映射迟早会错位，而错位的表现是"界面说能贴图片、点下去报不支持"。
  const auto index = static_cast<std::uint32_t>(format);
  return index < 32 ? (1u << index) : 0u;
}

void ClipboardBridge::SetDetail(std::string detail) {
  Snapshot publish;
  bool changed = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_.detail = std::move(detail);
    changed = TakePublishLocked(&publish);
  }
  if (changed) {
    Publish(publish);
  }
}

bool ClipboardBridge::TakePublishLocked(Snapshot* out) {
  // 调用方已持有 mutex_。
  if (snapshot_.remote_seq == published_seq_ && snapshot_.pending_ready == published_pending_ &&
      snapshot_.assembling_received == published_received_ &&
      snapshot_.detail == published_detail_) {
    return false;
  }
  published_seq_ = snapshot_.remote_seq;
  published_pending_ = snapshot_.pending_ready;
  published_received_ = snapshot_.assembling_received;
  published_detail_ = snapshot_.detail;
  if (out != nullptr) {
    *out = snapshot_;
  }
  return true;
}

void ClipboardBridge::Publish(const Snapshot& snapshot) {
  // 锁外调用。state_sink_ 在 Attach 之前设一次、之后只读，所以这里不拿锁；
  // 拿锁的话 sink 里再调 Get() 就会自锁死（std::mutex 不可重入）。
  if (state_sink_) {
    state_sink_(snapshot);
  }
}

void ClipboardBridge::Attach(PeerSession& session, Clock& clock) {
  session_ = &session;
  clock_ = &clock;
  channel_.Reset(backend_);
  channel_.set_path_mapper(path_mapper_);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_.local_available = backend_ != nullptr;
  }

  channel_.set_notice_sink([this](const protocol::Clipboard& notice) {
    if (session_ != nullptr) {
      (void)session_->SendClipboard(notice);
    }
  });
  channel_.set_send_sink([this](const protocol::ClipboardData& data) {
    if (session_ != nullptr) {
      (void)session_->SendClipboardData(data);
    }
  });
  // 拼好的内容：**不自动写本机剪贴板**（延迟渲染的意义就是用户先看到再决定）。
  // 只记下来并更新快照，等 UI 点"粘贴到本机"。
  channel_.set_data_sink([this](const protocol::ClipboardData& data) {
    std::string detail;
    if (!data.error_code.empty()) {
      detail = data.error_code;
      if (!data.message.empty()) {
        detail += ": " + data.message;
      }
    }
    Snapshot publish;
    bool changed = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (data.error_code.empty()) {
        pending_ = data;
        pending_ready_ = true;
        snapshot_.pending_ready = true;
        snapshot_.detail = "fetched " + std::to_string(data.total) + " bytes";
      } else {
        pending_ready_ = false;
        snapshot_.pending_ready = false;
        snapshot_.detail = std::move(detail);
      }
      changed = TakePublishLocked(&publish);
    }
    if (changed) {
      Publish(publish);
    }
  });

  session.SetClipboardHandler([this](const protocol::Clipboard& notice) {
    channel_.OnNotice(notice);
    Snapshot publish;
    bool changed = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      snapshot_.has_remote = channel_.has_remote();
      snapshot_.remote_seq = channel_.remote().seq;
      snapshot_.remote_formats = 0;
      for (const protocol::ClipboardFormat format : channel_.remote().formats) {
        snapshot_.remote_formats |= FormatBit(format);
      }
      snapshot_.remote_hint = ClipboardHint(channel_.remote());
      snapshot_.remote_sensitive = channel_.remote().sensitive;
      changed = TakePublishLocked(&publish);
    }
    if (changed) {
      Publish(publish);
    }
  });
  session.SetClipboardGetHandler(
      [this](const protocol::ClipboardGet& request) { channel_.OnGet(request); });
  session.SetClipboardDataHandler(
      [this](const protocol::ClipboardData& data) { channel_.OnData(data); });
}

void ClipboardBridge::Pump() {
  if (shutdown_ || clock_ == nullptr) {
    return;
  }
  // 本端剪贴板变了就推一条通知（节流在 Poll 里）。
  (void)channel_.Poll(clock_->NowUs() / 1000u);

  std::deque<Request> pending_requests;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pending_requests.swap(requests_);
    snapshot_.assembling_total = channel_.assembling_total();
    snapshot_.assembling_received = channel_.assembling_received();
  }
  for (const Request& request : pending_requests) {
    ApplyRequest(request);
  }
  Snapshot publish;
  bool changed = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    changed = TakePublishLocked(&publish);
  }
  if (changed) {
    Publish(publish);
  }
}

void ClipboardBridge::ApplyRequest(const Request& request) {
  switch (request.kind) {
    case RequestKind::kFetch: {
      protocol::ClipboardGet get{};
      if (!channel_.BuildRequest(request.format, &get)) {
        SetDetail("peer has no clipboard notice yet");
        return;
      }
      if (session_ != nullptr) {
        (void)session_->SendClipboardGet(get);
        SetDetail("requested " + std::string(protocol::ClipboardFormatName(request.format)));
      }
      return;
    }
    case RequestKind::kPush: {
      if (!channel_.PushLocal(clock_ == nullptr ? 0 : clock_->NowUs() / 1000u)) {
        SetDetail("cannot read local clipboard");
        return;
      }
      SetDetail("pushed local clipboard");
      return;
    }
    case RequestKind::kApply: {
      protocol::ClipboardData data{};
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pending_ready_) {
          snapshot_.detail = "nothing fetched yet";
          return;
        }
        data = pending_;
      }
      const Status applied = channel_.ApplyRemote(data);
      if (IsOk(applied)) {
        Snapshot publish;
        bool changed = false;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          snapshot_.applied_seq = data.seq;
          snapshot_.detail = "applied to local clipboard";
          changed = TakePublishLocked(&publish);
        }
        if (changed) {
          Publish(publish);
        }
        return;
      }
      if (applied == Status::NotSupported) {
        // Files 格式：不写剪贴板，要逐条 file_get 落盘。界面据此走文件那条路。
        SetDetail("files must be downloaded, not pasted");
        return;
      }
      SetDetail(std::string("cannot write local clipboard: ") + StatusName(applied));
      return;
    }
  }
}

void ClipboardBridge::Shutdown(std::string_view /*reason*/) {
  shutdown_ = true;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    requests_.clear();
    pending_ready_ = false;
    snapshot_.pending_ready = false;
  }
  session_ = nullptr;
}

bool ClipboardBridge::RequestFetch(protocol::ClipboardFormat format) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (shutdown_ || !snapshot_.has_remote) {
    return false;
  }
  requests_.push_back(Request{RequestKind::kFetch, format});
  return true;
}

bool ClipboardBridge::RequestPush() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (shutdown_ || backend_ == nullptr) {
    return false;
  }
  requests_.push_back(Request{RequestKind::kPush, protocol::ClipboardFormat::Text});
  return true;
}

bool ClipboardBridge::RequestApply() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (shutdown_ || !pending_ready_) {
    return false;
  }
  requests_.push_back(Request{RequestKind::kApply, protocol::ClipboardFormat::Text});
  return true;
}

ClipboardBridge::Snapshot ClipboardBridge::Get() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return snapshot_;
}

}  // namespace session
}  // namespace nycdesk
