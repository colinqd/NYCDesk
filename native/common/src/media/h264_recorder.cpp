// H.264 录像器实现：状态机 + 有界队列 + 写线程 + 默认 MP4 写入端。

#include "nycdesk/media/h264_recorder.hpp"

#include <chrono>
#include <filesystem>
#include <system_error>
#include <utility>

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
    : kind_(kind), options_(options) {
  if (options_.queue_capacity == 0) {
    options_.queue_capacity = 1;
  }
}

H264Recorder::~H264Recorder() {
  Shutdown(MonotonicUs(), 5000);
  std::thread to_join;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (writer_.joinable()) {
      to_join = std::move(writer_);
    }
  }
  if (to_join.joinable()) {
    to_join.join();
  }
}

void H264Recorder::SetStateCallback(std::function<void(RecordingState)> callback) {
  std::lock_guard<std::mutex> lock(mutex_);
  state_callback_ = std::move(callback);
}

void H264Recorder::SetWriterFactory(RecordingWriterFactory factory) {
  std::lock_guard<std::mutex> lock(mutex_);
  writer_factory_ = std::move(factory);
}

void H264Recorder::ResetLocked() {
  queue_.clear();
  directory_.clear();
  target_path_.clear();
  final_path_.clear();
  message_.clear();
  pending_notice_.clear();
  failure_message_.clear();
  writer_started_ = false;
  stop_requested_ = false;
  abort_requested_ = false;
  failed_ = false;
  keyframe_requested_ = false;
  start_ms_ = 0;
  last_keyframe_request_ms_ = 0;
  first_pts_us_ = 0;
  last_pts_us_ = 0;
  stop_pts_us_ = 0;
  frames_ = 0;
  bytes_ = 0;
  duration_ms_ = 0;
  width_ = 0;
  height_ = 0;
  cached_sps_.clear();
  cached_pps_.clear();
  active_sps_.clear();
  active_pps_.clear();
}

void H264Recorder::CancelWaitingLocked(const char* notice) {
  cached_sps_.clear();
  cached_pps_.clear();
  target_path_.clear();
  message_ = notice == nullptr ? std::string() : std::string(notice);
  state_ = RecordingState::kIdle;
}

void H264Recorder::Notify(RecordingState state) {
  std::function<void(RecordingState)> callback;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    callback = state_callback_;
  }
  if (callback) {
    try {
      callback(state);
    } catch (...) {
    }
  }
}

Status H264Recorder::Start(const std::string& directory, std::uint64_t epoch_ms,
                           std::uint64_t now_ms) {
  if (directory.empty()) {
    return Status::InvalidArgument;
  }
  const Status ensured = EnsureRecordingDirectory(directory);
  if (!IsOk(ensured)) {
    return ensured;
  }
  std::string target;
  for (int attempt = 0; attempt < 1000; ++attempt) {
    const std::string name = std::string("NYCDesk-") + RecordingKindTag(kind_) + "-" +
                             std::to_string(epoch_ms) +
                             (attempt == 0 ? std::string() : "-" + std::to_string(attempt + 1)) +
                             ".mp4";
    const std::string candidate = JoinPath(directory, name);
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
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == RecordingState::kWaitingKeyframe || state_ == RecordingState::kRecording ||
        state_ == RecordingState::kFinalizing) {
      return Status::Busy;
    }
    previous = std::move(writer_);
  }
  if (previous.joinable()) {
    previous.join();
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == RecordingState::kWaitingKeyframe || state_ == RecordingState::kRecording ||
        state_ == RecordingState::kFinalizing) {
      return Status::Busy;
    }
    ResetLocked();
    directory_ = directory;
    target_path_ = target;
    start_ms_ = now_ms;
    state_ = RecordingState::kWaitingKeyframe;
  }
  Notify(RecordingState::kWaitingKeyframe);
  return Status::Ok;
}

Status H264Recorder::Stop(std::uint64_t now_us) {
  RecordingState notify_state = RecordingState::kIdle;
  bool notify = false;
  bool wake_writer = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == RecordingState::kWaitingKeyframe) {
      CancelWaitingLocked("已取消：未收到关键帧，未生成录像文件");
      notify_state = RecordingState::kIdle;
      notify = true;
    } else if (state_ == RecordingState::kRecording) {
      stop_requested_ = true;
      stop_pts_us_ = RelativePts(now_us, first_pts_us_);
      state_ = RecordingState::kFinalizing;
      notify_state = RecordingState::kFinalizing;
      notify = true;
      wake_writer = true;
    }
  }
  if (notify) {
    Notify(notify_state);
  }
  if (wake_writer) {
    cv_.notify_all();
  }
  return Status::Ok;
}

bool H264Recorder::PollKeyframeRequest(std::uint64_t now_ms, bool* send_request) {
  if (send_request != nullptr) {
    *send_request = false;
  }
  bool timed_out = false;
  bool request = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != RecordingState::kWaitingKeyframe) {
      return false;
    }
    const std::uint64_t elapsed = now_ms >= start_ms_ ? now_ms - start_ms_ : 0;
    if (elapsed >= options_.keyframe_timeout_ms) {
      cached_sps_.clear();
      cached_pps_.clear();
      target_path_.clear();
      message_ = "未等到关键帧：请确认画面正在推流";
      state_ = RecordingState::kFailed;
      timed_out = true;
    } else if (!keyframe_requested_ ||
               now_ms >= last_keyframe_request_ms_ + options_.keyframe_retry_ms) {
      keyframe_requested_ = true;
      last_keyframe_request_ms_ = now_ms;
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

void H264Recorder::OfferFrame(const std::uint8_t* annexb, std::size_t size, bool keyframe,
                              std::uint64_t recv_us) {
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
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == RecordingState::kWaitingKeyframe) {
      if (info.has_sps) {
        cached_sps_ = info.sps;
      }
      if (info.has_pps) {
        cached_pps_ = info.pps;
      }
      if (!keyframe || !info.has_idr || cached_sps_.empty() || cached_pps_.empty()) {
        return;
      }
      H264SpsInfo sps_info{};
      if (!ParseH264Sps(cached_sps_.data(), cached_sps_.size(), &sps_info)) {
        return;
      }
      active_sps_ = cached_sps_;
      active_pps_ = cached_pps_;
      width_ = sps_info.width;
      height_ = sps_info.height;
      first_pts_us_ = recv_us;
      last_pts_us_ = 0;
      QueuedSample sample;
      sample.keyframe = true;
      sample.pts_us = 0;
      if (!info.has_sps || !info.has_pps) {
        AppendStartCodeNal(&sample.data, active_sps_);
        AppendStartCodeNal(&sample.data, active_pps_);
      }
      sample.data.insert(sample.data.end(), annexb, annexb + size);
      queue_.push_back(std::move(sample));
      state_ = RecordingState::kRecording;
      notify_state = RecordingState::kRecording;
      notify = true;
      if (!writer_started_) {
        writer_started_ = true;
        try {
          writer_ = std::thread(&H264Recorder::WriterLoop, this);
        } catch (...) {
          writer_started_ = false;
          queue_.clear();
          message_ = "无法启动录像写线程";
          state_ = RecordingState::kFailed;
          notify_state = RecordingState::kFailed;
          failed_ = true;
        }
      }
      wake_writer = true;
    } else if (state_ == RecordingState::kRecording) {
      bool changed = false;
      if (info.has_sps && info.sps != active_sps_) {
        changed = true;
      }
      if (info.has_pps && info.pps != active_pps_) {
        changed = true;
      }
      if (info.has_sps) {
        H264SpsInfo sps_info{};
        if (ParseH264Sps(info.sps.data(), info.sps.size(), &sps_info) &&
            (sps_info.width != width_ || sps_info.height != height_)) {
          changed = true;
        }
      }
      if (changed) {
        pending_notice_ = "分辨率已变化，已停止，请重新开始";
        stop_requested_ = true;
        stop_pts_us_ = RelativePts(recv_us, first_pts_us_);
        state_ = RecordingState::kFinalizing;
        notify_state = RecordingState::kFinalizing;
        notify = true;
        wake_writer = true;
      } else if (queue_.size() >= options_.queue_capacity) {
        failed_ = true;
        failure_message_ = "写入速度跟不上帧率，已停止以避免生成不完整文件";
        abort_requested_ = true;
        stop_requested_ = true;
        stop_pts_us_ = RelativePts(recv_us, first_pts_us_);
        queue_.clear();
        state_ = RecordingState::kFinalizing;
        notify_state = RecordingState::kFinalizing;
        notify = true;
        wake_writer = true;
      } else {
        const std::uint64_t rel = recv_us > first_pts_us_ ? recv_us - first_pts_us_ : 0;
        std::uint64_t pts = rel;
        if (pts <= last_pts_us_) {
          pts = last_pts_us_ + 1000;
        }
        QueuedSample sample;
        sample.data.assign(annexb, annexb + size);
        sample.pts_us = pts;
        sample.keyframe = keyframe && info.has_idr;
        last_pts_us_ = pts;
        queue_.push_back(std::move(sample));
        wake_writer = true;
      }
    }
  }
  if (notify) {
    Notify(notify_state);
  }
  if (wake_writer) {
    cv_.notify_all();
  }
}

void H264Recorder::OnStreamStopped(std::uint64_t now_us) {
  if (kind_ != RecordingKind::kCamera) {
    return;
  }
  RecordingState notify_state = RecordingState::kIdle;
  bool notify = false;
  bool wake_writer = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == RecordingState::kWaitingKeyframe) {
      CancelWaitingLocked("摄像头画面已停止，未生成录像文件");
      notify_state = RecordingState::kIdle;
      notify = true;
    } else if (state_ == RecordingState::kRecording) {
      pending_notice_ = "摄像头画面已停止，已保存已录部分";
      stop_requested_ = true;
      stop_pts_us_ = RelativePts(now_us, first_pts_us_);
      state_ = RecordingState::kFinalizing;
      notify_state = RecordingState::kFinalizing;
      notify = true;
      wake_writer = true;
    }
  }
  if (notify) {
    Notify(notify_state);
  }
  if (wake_writer) {
    cv_.notify_all();
  }
}

void H264Recorder::Shutdown(std::uint64_t now_us, std::uint32_t wait_ms) {
  RecordingState notify_state = RecordingState::kIdle;
  bool notify = false;
  bool wake_writer = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == RecordingState::kWaitingKeyframe) {
      CancelWaitingLocked("会话已结束，未生成录像文件");
      notify_state = RecordingState::kIdle;
      notify = true;
    } else if (state_ == RecordingState::kRecording) {
      pending_notice_ = "会话已结束，已保存已录部分";
      stop_requested_ = true;
      stop_pts_us_ = RelativePts(now_us, first_pts_us_);
      state_ = RecordingState::kFinalizing;
      notify_state = RecordingState::kFinalizing;
      notify = true;
      wake_writer = true;
    }
  }
  if (notify) {
    Notify(notify_state);
  }
  if (wake_writer) {
    cv_.notify_all();
  }
  WaitFinalized(wait_ms);
  std::thread to_join;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (writer_.joinable()) {
      to_join = std::move(writer_);
    }
  }
  if (to_join.joinable()) {
    to_join.join();
  }
}

bool H264Recorder::WaitFinalized(std::uint32_t timeout_ms) {
  std::unique_lock<std::mutex> lock(mutex_);
  return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                      [this]() { return state_ != RecordingState::kFinalizing; });
}

RecordingSnapshot H264Recorder::Snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  RecordingSnapshot snapshot{};
  snapshot.state = state_;
  snapshot.frames = frames_;
  snapshot.bytes = bytes_;
  snapshot.duration_ms = duration_ms_;
  snapshot.width = width_;
  snapshot.height = height_;
  return snapshot;
}

std::string H264Recorder::message() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return message_;
}

std::string H264Recorder::path() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return final_path_;
}

void H264Recorder::WriterLoop() {
  RecordingWriterFactory factory;
  std::string target;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    factory = writer_factory_;
    target = target_path_;
  }
  std::unique_ptr<H264RecordingWriter> writer;
  bool opened = false;
  for (;;) {
    QueuedSample sample;
    bool have_sample = false;
    bool finish = false;
    bool abort = false;
    std::uint64_t end_pts_us = 0;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      cv_.wait(lock, [this]() { return !queue_.empty() || stop_requested_ || abort_requested_; });
      if (abort_requested_) {
        abort = true;
      } else if (!queue_.empty()) {
        sample = std::move(queue_.front());
        queue_.pop_front();
        have_sample = true;
      } else if (stop_requested_) {
        finish = true;
        end_pts_us = stop_pts_us_;
      }
    }
    if (abort) {
      if (writer) {
        writer->Abort();
      }
      std::function<void(RecordingState)> callback;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        message_ = failure_message_.empty() ? std::string("保存失败：写入录像文件失败")
                                            : failure_message_;
        state_ = RecordingState::kFailed;
        callback = state_callback_;
      }
      cv_.notify_all();
      if (callback) {
        try {
          callback(RecordingState::kFailed);
        } catch (...) {
        }
      }
      return;
    }
    if (have_sample) {
      if (!writer) {
        writer = factory ? factory() : std::unique_ptr<H264RecordingWriter>(new Mp4FileWriter());
      }
      Status status = Status::Ok;
      if (!opened) {
        status = writer->Open(target);
        if (IsOk(status)) {
          opened = true;
        }
      }
      if (IsOk(status)) {
        status = writer->WriteSample(sample.data.data(), sample.data.size(), sample.pts_us,
                                     sample.keyframe);
      }
      if (!IsOk(status)) {
        writer->Abort();
        const std::string failure = FailureMessage(status, !opened);
        std::function<void(RecordingState)> callback;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          failed_ = true;
          failure_message_ = failure;
          queue_.clear();
          abort_requested_ = true;
          stop_requested_ = true;
          message_ = failure;
          state_ = RecordingState::kFailed;
          callback = state_callback_;
        }
        cv_.notify_all();
        if (callback) {
          try {
            callback(RecordingState::kFailed);
          } catch (...) {
          }
        }
        return;
      }
      {
        std::lock_guard<std::mutex> lock(mutex_);
        ++frames_;
        bytes_ += sample.data.size();
      }
      continue;
    }
    if (finish) {
      if (!opened || !writer) {
        std::function<void(RecordingState)> callback;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          message_ = "保存失败：没有可写入的视频样本";
          state_ = RecordingState::kFailed;
          callback = state_callback_;
        }
        cv_.notify_all();
        if (callback) {
          try {
            callback(RecordingState::kFailed);
          } catch (...) {
          }
        }
        return;
      }
      const Status status = writer->Finish(end_pts_us);
      if (IsOk(status)) {
        const std::string saved_path = writer->final_path();
        const std::uint64_t duration = writer->duration_ms();
        std::function<void(RecordingState)> callback;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          final_path_ = saved_path;
          duration_ms_ = duration;
          message_ = pending_notice_;
          state_ = RecordingState::kIdle;
          callback = state_callback_;
        }
        cv_.notify_all();
        if (callback) {
          try {
            callback(RecordingState::kIdle);
          } catch (...) {
          }
        }
      } else {
        writer->Abort();
        const std::string failure = FailureMessage(status, false);
        std::function<void(RecordingState)> callback;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          message_ = failure;
          state_ = RecordingState::kFailed;
          callback = state_callback_;
        }
        cv_.notify_all();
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

}  // namespace media
}  // namespace nycdesk
