// H.264 录像器实现：状态机 + 有界队列 + 写线程 + 默认 MP4 写入端。

#include "nycdesk/media/h264_recorder.hpp"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/path_util.hpp"
#include "nycdesk/media/mp4_muxer.hpp"
#include "nycdesk/platform/file_ops.hpp"

namespace nycdesk {
namespace media {
namespace {

namespace fs = std::filesystem;

std::uint64_t RelativePts(std::uint64_t now_us, std::uint64_t first_us) {
  return now_us > first_us ? now_us - first_us : 0;
}

void AppendStartCodeNal(std::vector<std::uint8_t>* out, const std::vector<std::uint8_t>& nal) {
  const std::uint8_t start_code[4] = {0, 0, 0, 1};
  out->insert(out->end(), start_code, start_code + sizeof(start_code));
  out->insert(out->end(), nal.begin(), nal.end());
}

std::string FailureMessage(Status status, bool opening) {
  switch (status) {
    case Status::DiskFull:
      return "保存失败：磁盘空间不足";
    case Status::AccessDenied:
      return "保存失败：无写入权限";
    case Status::AlreadyExists:
      return "保存失败：同名文件已存在";
    case Status::NotSupported:
      return "保存失败：录像文件超过 4 GiB 上限";
    default:
      return opening ? "保存失败：无法创建录像文件" : "保存失败：写入录像文件失败";
  }
}

class Mp4FileWriter final : public H264RecordingWriter {
 public:
  Status Open(const std::string& final_path) override { return muxer_.Open(final_path); }

  Status WriteSample(const std::uint8_t* annexb, std::size_t size, std::uint64_t pts_us,
                     bool keyframe) override {
    return muxer_.AddSample(annexb, size, pts_us, keyframe);
  }

  Status Finish(std::uint64_t end_pts_us) override { return muxer_.Finish(end_pts_us); }

  void Abort() override { muxer_.Abort(); }

  const std::string& final_path() const override { return muxer_.final_path(); }

  std::uint64_t duration_ms() const override { return muxer_.duration_ms(); }

 private:
  Mp4Muxer muxer_;
};

}  // namespace

struct H264Recorder::Core : public std::enable_shared_from_this<H264Recorder::Core> {
  struct QueuedSample {
    std::vector<std::uint8_t> data;
    std::uint64_t pts_us{0};
    bool keyframe{false};
  };

  Core(RecordingKind recording_kind, RecordingOptions recording_options)
      : kind(recording_kind), options(recording_options) {
    if (options.queue_capacity == 0) {
      options.queue_capacity = 1;
    }
  }

  void SetStateCallback(std::function<void(RecordingState)> callback) {
    std::lock_guard<std::mutex> lock(mutex);
    state_callback = std::move(callback);
  }

  void ResetLocked() {
    queue.clear();
    directory.clear();
    target_path.clear();
    final_path.clear();
    message.clear();
    pending_notice.clear();
    failure_message.clear();
    writer_started = false;
    writer_exited = true;
    stop_requested = false;
    abort_requested = false;
    failed = false;
    keyframe_requested = false;
    start_ms = 0;
    last_keyframe_request_ms = 0;
    first_pts_us = 0;
    last_pts_us = 0;
    stop_pts_us = 0;
    frames = 0;
    bytes = 0;
    duration_ms = 0;
    width = 0;
    height = 0;
    cached_sps.clear();
    cached_pps.clear();
    active_sps.clear();
    active_pps.clear();
  }

  void CancelWaitingLocked(const char* notice) {
    cached_sps.clear();
    cached_pps.clear();
    target_path.clear();
    message = notice == nullptr ? std::string() : std::string(notice);
    state = RecordingState::kIdle;
  }

  void Notify(RecordingState notify_state) {
    std::function<void(RecordingState)> callback;
    {
      std::lock_guard<std::mutex> lock(mutex);
      callback = state_callback;
    }
    if (callback) {
      try {
        callback(notify_state);
      } catch (...) {
      }
    }
  }

  Status Start(const std::string& target_directory, std::uint64_t epoch_ms, std::uint64_t now_ms) {
    if (target_directory.empty()) {
      return Status::InvalidArgument;
    }
    const Status ensured = EnsureRecordingDirectory(target_directory);
    if (!IsOk(ensured)) {
      return ensured;
    }
    std::string target;
    for (int attempt = 0; attempt < 1000; ++attempt) {
      const std::string name = std::string("NYCDesk-") + RecordingKindTag(kind) + "-" +
                               std::to_string(epoch_ms) +
                               (attempt == 0 ? std::string() : "-" + std::to_string(attempt + 1)) +
                               ".mp4";
      const std::string candidate = JoinPath(target_directory, name);
      platform::EntryInfo part{};
      platform::EntryInfo full{};
      const Status part_status = platform::QueryEntryInfo(candidate + ".part", &part);
      const Status full_status = platform::QueryEntryInfo(candidate, &full);
      if (!IsOk(part_status) || !IsOk(full_status)) {
        return Status::IoError;
      }
      if (!part.exists && !full.exists) {
        target = candidate;
        break;
      }
    }
    if (target.empty()) {
      return Status::AlreadyExists;
    }
    std::thread previous;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (state == RecordingState::kWaitingKeyframe || state == RecordingState::kRecording ||
          state == RecordingState::kFinalizing) {
        return Status::Busy;
      }
      previous = std::move(writer);
    }
    if (previous.joinable()) {
      previous.join();
    }
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (state == RecordingState::kWaitingKeyframe || state == RecordingState::kRecording ||
          state == RecordingState::kFinalizing) {
        return Status::Busy;
      }
      ResetLocked();
      directory = target_directory;
      target_path = target;
      start_ms = now_ms;
      state = RecordingState::kWaitingKeyframe;
    }
    Notify(RecordingState::kWaitingKeyframe);
    return Status::Ok;
  }

  Status Stop(std::uint64_t now_us) {
    RecordingState notify_state = RecordingState::kIdle;
    bool notify = false;
    bool wake_writer = false;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (state == RecordingState::kWaitingKeyframe) {
        CancelWaitingLocked("已取消：未收到关键帧，未生成录像文件");
        notify_state = RecordingState::kIdle;
        notify = true;
      } else if (state == RecordingState::kRecording) {
        stop_requested = true;
        stop_pts_us = RelativePts(now_us, first_pts_us);
        state = RecordingState::kFinalizing;
        notify_state = RecordingState::kFinalizing;
        notify = true;
        wake_writer = true;
      }
    }
    if (notify) {
      Notify(notify_state);
    }
    if (wake_writer) {
      cv.notify_all();
    }
    return Status::Ok;
  }

  bool PollKeyframeRequest(std::uint64_t now_ms, bool* send_request) {
    if (send_request != nullptr) {
      *send_request = false;
    }
    bool timed_out = false;
    bool request = false;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (state != RecordingState::kWaitingKeyframe) {
        return false;
      }
      const std::uint64_t elapsed = now_ms >= start_ms ? now_ms - start_ms : 0;
      if (elapsed >= options.keyframe_timeout_ms) {
        cached_sps.clear();
        cached_pps.clear();
        target_path.clear();
        message = "未等到关键帧：请确认画面正在推流";
        state = RecordingState::kFailed;
        timed_out = true;
      } else if (!keyframe_requested ||
                 now_ms >= last_keyframe_request_ms + options.keyframe_retry_ms) {
        keyframe_requested = true;
        last_keyframe_request_ms = now_ms;
        request = true;
      }
    }
    if (timed_out) {
      Notify(RecordingState::kFailed);
      return false;
    }
    if (request && send_request != nullptr) {
      *send_request = true;
    }
    return true;
  }

  void OfferFrame(const std::uint8_t* annexb, std::size_t size, bool keyframe, std::uint64_t recv_us) {
    if (annexb == nullptr || size == 0) {
      return;
    }
    H264AccessUnitInfo info{};
    if (!ScanH264AccessUnit(annexb, size, &info)) {
      return;
    }
    RecordingState notify_state = RecordingState::kIdle;
    bool notify = false;
    bool wake_writer = false;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (state == RecordingState::kWaitingKeyframe) {
        if (info.has_sps) {
          cached_sps = info.sps;
        }
        if (info.has_pps) {
          cached_pps = info.pps;
        }
        if (!keyframe || !info.has_idr || cached_sps.empty() || cached_pps.empty()) {
          return;
        }
        H264SpsInfo sps_info{};
        if (!ParseH264Sps(cached_sps.data(), cached_sps.size(), &sps_info)) {
          return;
        }
        active_sps = cached_sps;
        active_pps = cached_pps;
        width = sps_info.width;
        height = sps_info.height;
        first_pts_us = recv_us;
        last_pts_us = 0;
        QueuedSample sample;
        sample.keyframe = true;
        sample.pts_us = 0;
        if (!info.has_sps || !info.has_pps) {
          AppendStartCodeNal(&sample.data, active_sps);
          AppendStartCodeNal(&sample.data, active_pps);
        }
        sample.data.insert(sample.data.end(), annexb, annexb + size);
        queue.push_back(std::move(sample));
        state = RecordingState::kRecording;
        notify_state = RecordingState::kRecording;
        notify = true;
        if (!writer_started) {
          writer_started = true;
          writer_exited = false;
          const std::uint64_t generation = ++writer_generation;
          try {
            std::shared_ptr<Core> self = shared_from_this();
            writer = std::thread([self, generation]() { self->WriterLoop(generation); });
          } catch (...) {
            writer_started = false;
            writer_exited = true;
            queue.clear();
            message = "无法启动录像写线程";
            state = RecordingState::kFailed;
            notify_state = RecordingState::kFailed;
            failed = true;
          }
        }
        wake_writer = true;
      } else if (state == RecordingState::kRecording) {
        bool changed = false;
        if (info.has_sps && info.sps != active_sps) {
          changed = true;
        }
        if (info.has_pps && info.pps != active_pps) {
          changed = true;
        }
        if (info.has_sps) {
          H264SpsInfo sps_info{};
          if (ParseH264Sps(info.sps.data(), info.sps.size(), &sps_info) &&
              (sps_info.width != width || sps_info.height != height)) {
            changed = true;
          }
        }
        if (changed) {
          pending_notice = "分辨率已变化，已停止，请重新开始";
          stop_requested = true;
          stop_pts_us = RelativePts(recv_us, first_pts_us);
          state = RecordingState::kFinalizing;
          notify_state = RecordingState::kFinalizing;
          notify = true;
          wake_writer = true;
        } else if (queue.size() >= options.queue_capacity) {
          failed = true;
          failure_message = "写入速度跟不上帧率，已停止以避免生成不完整文件";
          abort_requested = true;
          stop_requested = true;
          stop_pts_us = RelativePts(recv_us, first_pts_us);
          queue.clear();
          state = RecordingState::kFinalizing;
          notify_state = RecordingState::kFinalizing;
          notify = true;
          wake_writer = true;
        } else {
          const std::uint64_t rel = recv_us > first_pts_us ? recv_us - first_pts_us : 0;
          std::uint64_t pts = rel;
          if (pts <= last_pts_us) {
            pts = last_pts_us + 1000;
          }
          QueuedSample sample;
          sample.data.assign(annexb, annexb + size);
          sample.pts_us = pts;
          sample.keyframe = keyframe && info.has_idr;
          last_pts_us = pts;
          queue.push_back(std::move(sample));
          wake_writer = true;
        }
      }
    }
    if (notify) {
      Notify(notify_state);
    }
    if (wake_writer) {
      cv.notify_all();
    }
  }

  void OnStreamStopped(std::uint64_t now_us) {
    if (kind != RecordingKind::kCamera) {
      return;
    }
    RecordingState notify_state = RecordingState::kIdle;
    bool notify = false;
    bool wake_writer = false;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (state == RecordingState::kWaitingKeyframe) {
        CancelWaitingLocked("摄像头画面已停止，未生成录像文件");
        notify_state = RecordingState::kIdle;
        notify = true;
      } else if (state == RecordingState::kRecording) {
        pending_notice = "摄像头画面已停止，已保存已录部分";
        stop_requested = true;
        stop_pts_us = RelativePts(now_us, first_pts_us);
        state = RecordingState::kFinalizing;
        notify_state = RecordingState::kFinalizing;
        notify = true;
        wake_writer = true;
      }
    }
    if (notify) {
      Notify(notify_state);
    }
    if (wake_writer) {
      cv.notify_all();
    }
  }

  void Shutdown(std::uint64_t now_us, std::uint32_t wait_ms) {
    RecordingState notify_state = RecordingState::kIdle;
    bool notify = false;
    bool wake_writer = false;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (state == RecordingState::kWaitingKeyframe) {
        CancelWaitingLocked("会话已结束，未生成录像文件");
        notify_state = RecordingState::kIdle;
        notify = true;
      } else if (state == RecordingState::kRecording) {
        pending_notice = "会话已结束，已保存已录部分";
        stop_requested = true;
        stop_pts_us = RelativePts(now_us, first_pts_us);
        state = RecordingState::kFinalizing;
        notify_state = RecordingState::kFinalizing;
        notify = true;
        wake_writer = true;
      }
    }
    if (notify) {
      Notify(notify_state);
    }
    if (wake_writer) {
      cv.notify_all();
    }
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!writer.joinable() && !writer_exited) {
        // 写线程已在上一轮 Shutdown 超时后 detach：它持有 shared_ptr<Core> 自行收尾。
        // 这里（尤其是 H264Recorder 析构路径）不能再 wait_for(wait_ms)，否则双路写盘都卡时
        // destroy 会被每路再拖 5s，超过 FFI destroy 的 16s 上限。
        return;
      }
    }
    std::thread to_join;
    bool timed_out = false;
    {
      std::unique_lock<std::mutex> lock(mutex);
      cv.wait_for(lock, std::chrono::milliseconds(wait_ms), [this]() {
        return state != RecordingState::kFinalizing && writer_exited;
      });
      timed_out = !(state != RecordingState::kFinalizing && writer_exited);
      if (writer.joinable()) {
        to_join = std::move(writer);
      }
    }
    if (to_join.joinable()) {
      if (timed_out) {
        // 写线程持有 Core 的 shared_ptr：detach 后它自己收尾并释放，H264Recorder 析构安全。
        to_join.detach();
      } else {
        to_join.join();
      }
    }
  }

  bool WaitFinalized(std::uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex);
    return cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                       [this]() { return state != RecordingState::kFinalizing; });
  }

  RecordingSnapshot Snapshot() const {
    std::lock_guard<std::mutex> lock(mutex);
    RecordingSnapshot snapshot{};
    snapshot.state = state;
    snapshot.frames = frames;
    snapshot.bytes = bytes;
    snapshot.duration_ms = duration_ms;
    if (state == RecordingState::kRecording || state == RecordingState::kFinalizing) {
      snapshot.duration_ms = last_pts_us / 1000u;
    }
    snapshot.width = width;
    snapshot.height = height;
    return snapshot;
  }

  std::string Message() const {
    std::lock_guard<std::mutex> lock(mutex);
    return message;
  }

  std::string Path() const {
    std::lock_guard<std::mutex> lock(mutex);
    return final_path;
  }

  void WriterLoop(std::uint64_t generation) {
    struct ExitGuard {
      Core* core;
      std::uint64_t generation;
      ~ExitGuard() {
        {
          std::lock_guard<std::mutex> lock(core->mutex);
          if (core->writer_generation == generation) {
            core->writer_exited = true;
          }
        }
        core->cv.notify_all();
      }
    } exit_guard{this, generation};

    RecordingWriterFactory factory;
    std::string target;
    {
      std::lock_guard<std::mutex> lock(mutex);
      factory = writer_factory;
      target = target_path;
    }
    std::unique_ptr<H264RecordingWriter> writer_instance;
    bool opened = false;
    for (;;) {
      QueuedSample sample;
      bool have_sample = false;
      bool finish = false;
      bool abort = false;
      std::uint64_t end_pts_us = 0;
      {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this]() { return !queue.empty() || stop_requested || abort_requested; });
        if (abort_requested) {
          abort = true;
        } else if (!queue.empty()) {
          sample = std::move(queue.front());
          queue.pop_front();
          have_sample = true;
        } else if (stop_requested) {
          finish = true;
          end_pts_us = stop_pts_us;
        }
      }
      if (abort) {
        if (writer_instance) {
          writer_instance->Abort();
        }
        std::function<void(RecordingState)> callback;
        {
          std::lock_guard<std::mutex> lock(mutex);
          message = failure_message.empty() ? std::string("保存失败：写入录像文件失败")
                                            : failure_message;
          state = RecordingState::kFailed;
          callback = state_callback;
        }
        cv.notify_all();
        if (callback) {
          try {
            callback(RecordingState::kFailed);
          } catch (...) {
          }
        }
        return;
      }
      if (have_sample) {
        if (!writer_instance) {
          writer_instance = factory ? factory()
                                    : std::unique_ptr<H264RecordingWriter>(new Mp4FileWriter());
        }
        Status status = Status::Ok;
        if (!opened) {
          status = writer_instance->Open(target);
          if (IsOk(status)) {
            opened = true;
          }
        }
        if (IsOk(status)) {
          status = writer_instance->WriteSample(sample.data.data(), sample.data.size(),
                                                sample.pts_us, sample.keyframe);
        }
        if (!IsOk(status)) {
          writer_instance->Abort();
          const std::string failure = FailureMessage(status, !opened);
          std::function<void(RecordingState)> callback;
          {
            std::lock_guard<std::mutex> lock(mutex);
            failed = true;
            failure_message = failure;
            queue.clear();
            abort_requested = true;
            stop_requested = true;
            message = failure;
            state = RecordingState::kFailed;
            callback = state_callback;
          }
          cv.notify_all();
          if (callback) {
            try {
              callback(RecordingState::kFailed);
            } catch (...) {
            }
          }
          return;
        }
        {
          std::lock_guard<std::mutex> lock(mutex);
          ++frames;
          bytes += sample.data.size();
        }
        continue;
      }
      if (finish) {
        if (!opened || !writer_instance) {
          std::function<void(RecordingState)> callback;
          {
            std::lock_guard<std::mutex> lock(mutex);
            message = "保存失败：没有可写入的视频样本";
            state = RecordingState::kFailed;
            callback = state_callback;
          }
          cv.notify_all();
          if (callback) {
            try {
              callback(RecordingState::kFailed);
            } catch (...) {
            }
          }
          return;
        }
        const Status status = writer_instance->Finish(end_pts_us);
        if (IsOk(status)) {
          const std::string saved_path = writer_instance->final_path();
          const std::uint64_t saved_duration = writer_instance->duration_ms();
          std::function<void(RecordingState)> callback;
          {
            std::lock_guard<std::mutex> lock(mutex);
            final_path = saved_path;
            duration_ms = saved_duration;
            message = pending_notice;
            state = RecordingState::kIdle;
            callback = state_callback;
          }
          cv.notify_all();
          if (callback) {
            try {
              callback(RecordingState::kIdle);
            } catch (...) {
            }
          }
        } else {
          writer_instance->Abort();
          const std::string failure = FailureMessage(status, false);
          std::function<void(RecordingState)> callback;
          {
            std::lock_guard<std::mutex> lock(mutex);
            message = failure;
            state = RecordingState::kFailed;
            callback = state_callback;
          }
          cv.notify_all();
          if (callback) {
            try {
              callback(RecordingState::kFailed);
            } catch (...) {
            }
          }
        }
        return;
      }
    }
  }

  const RecordingKind kind;
  RecordingOptions options;

  mutable std::mutex mutex;
  std::condition_variable cv;
  std::function<void(RecordingState)> state_callback;
  RecordingWriterFactory writer_factory;

  RecordingState state{RecordingState::kIdle};
  std::string directory;
  std::string target_path;
  std::string final_path;
  std::string message;
  std::string pending_notice;
  std::string failure_message;
  std::thread writer;
  bool writer_started{false};
  bool writer_exited{true};
  std::uint64_t writer_generation{0};
  bool stop_requested{false};
  bool abort_requested{false};
  bool failed{false};
  bool keyframe_requested{false};
  std::uint64_t start_ms{0};
  std::uint64_t last_keyframe_request_ms{0};
  std::uint64_t first_pts_us{0};
  std::uint64_t last_pts_us{0};
  std::uint64_t stop_pts_us{0};
  std::deque<QueuedSample> queue;
  std::uint64_t frames{0};
  std::uint64_t bytes{0};
  std::uint64_t duration_ms{0};
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::vector<std::uint8_t> cached_sps;
  std::vector<std::uint8_t> cached_pps;
  std::vector<std::uint8_t> active_sps;
  std::vector<std::uint8_t> active_pps;
};

const char* RecordingKindTag(RecordingKind kind) noexcept {
  return kind == RecordingKind::kCamera ? "camera" : "screen";
}

Status EnsureRecordingDirectory(const std::string& directory) {
  if (directory.empty()) {
    return Status::InvalidArgument;
  }
  platform::PathInfo info{};
  const Status probed = platform::QueryPathInfo(directory, &info);
  if (IsOk(probed)) {
    return info.is_dir ? Status::Ok : Status::InvalidArgument;
  }
  if (probed != Status::NotFound) {
    return probed;
  }
  std::error_code error;
  fs::create_directories(fs::u8path(directory), error);
  if (error) {
    return Status::IoError;
  }
  const Status after = platform::QueryPathInfo(directory, &info);
  if (!IsOk(after)) {
    return after;
  }
  return info.is_dir ? Status::Ok : Status::InvalidArgument;
}

H264Recorder::H264Recorder(RecordingKind kind, RecordingOptions options)
    : core_(std::make_shared<Core>(kind, options)) {}

H264Recorder::~H264Recorder() { core_->Shutdown(MonotonicUs(), 5000); }

void H264Recorder::SetStateCallback(std::function<void(RecordingState)> callback) {
  core_->SetStateCallback(std::move(callback));
}

void H264Recorder::SetWriterFactory(RecordingWriterFactory factory) {
  std::lock_guard<std::mutex> lock(core_->mutex);
  core_->writer_factory = std::move(factory);
}

Status H264Recorder::Start(const std::string& directory, std::uint64_t epoch_ms,
                           std::uint64_t now_ms) {
  return core_->Start(directory, epoch_ms, now_ms);
}

Status H264Recorder::Stop(std::uint64_t now_us) { return core_->Stop(now_us); }

void H264Recorder::OfferFrame(const std::uint8_t* annexb, std::size_t size, bool keyframe,
                              std::uint64_t recv_us) {
  core_->OfferFrame(annexb, size, keyframe, recv_us);
}

bool H264Recorder::PollKeyframeRequest(std::uint64_t now_ms, bool* send_request) {
  return core_->PollKeyframeRequest(now_ms, send_request);
}

void H264Recorder::OnStreamStopped(std::uint64_t now_us) { core_->OnStreamStopped(now_us); }

void H264Recorder::Shutdown(std::uint64_t now_us, std::uint32_t wait_ms) {
  core_->Shutdown(now_us, wait_ms);
}

bool H264Recorder::WaitFinalized(std::uint32_t timeout_ms) {
  return core_->WaitFinalized(timeout_ms);
}

RecordingSnapshot H264Recorder::Snapshot() const { return core_->Snapshot(); }

std::string H264Recorder::message() const { return core_->Message(); }

std::string H264Recorder::path() const { return core_->Path(); }

RecordingKind H264Recorder::kind() const noexcept { return core_->kind; }

}  // namespace media
}  // namespace nycdesk
