#include "nycdesk/media/async_encoder.hpp"

#include <chrono>
#include <utility>

namespace nycdesk {
namespace media {

AsyncVideoEncoder::AsyncVideoEncoder(VideoEncoder* inner) : inner_(inner) {
  worker_ = std::thread([this]() { Worker(); });
}

AsyncVideoEncoder::~AsyncVideoEncoder() {
  Shutdown();
  delete inner_;
  inner_ = nullptr;
}

Status AsyncVideoEncoder::Configure(const EncoderConfig& config) {
  if (inner_ == nullptr) {
    return Status::InvalidArgument;
  }
  if (shutdown_.load()) {
    return Status::Internal;
  }
  std::lock_guard<std::mutex> lock(inner_mu_);
  return inner_->Configure(config);
}

Status AsyncVideoEncoder::Encode(ByteSpan bgra, std::uint32_t stride, std::uint64_t pts_us) {
  if (inner_ == nullptr || bgra.data == nullptr || bgra.size == 0 || stride == 0) {
    return Status::InvalidArgument;
  }
  if (shutdown_.load()) {
    return Status::Internal;
  }
  std::lock_guard<std::mutex> lock(mu_);
  if (shutdown_) {
    return Status::Internal;
  }
  if (job_ready_ || busy_.load(std::memory_order_relaxed)) {
    return Status::Busy;
  }
  job_.pixels.assign(bgra.data, bgra.data + bgra.size);
  job_.stride = stride;
  job_.pts_us = pts_us;
  job_ready_ = true;
  busy_.store(true, std::memory_order_release);
  cv_.notify_one();
  return Status::Ok;
}

Status AsyncVideoEncoder::CollectLocked(std::vector<ReadyPacket>* out) {
  for (;;) {
    EncodedPacket packet{};
    const Status taken = inner_->TakePacket(&packet);
    if (taken == Status::NotFound) {
      return Status::Ok;
    }
    if (!IsOk(taken)) {
      // 调用方持有 inner_mu_，但不持有 mu_；错误交给 Worker 在 mu_ 内写入
      // pending_error_，避免与 TakePacket 的读取竞争（NYCD-511 L3）。
      return taken;
    }
    ReadyPacket ready;
    if (packet.data != nullptr && packet.size > 0) {
      ready.bytes.assign(packet.data, packet.data + packet.size);
    }
    ready.keyframe = packet.keyframe;
    ready.pts_us = packet.pts_us;
    ready.frame_id = packet.frame_id;
    ready.nals = packet.nals;
    ready.has_sps_pps = packet.has_sps_pps;
    out->push_back(std::move(ready));
  }
}

void AsyncVideoEncoder::Worker() {
  for (;;) {
    Job job;
    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [this]() { return stop_ || job_ready_; });
      if (stop_) {
        break;
      }
      job.pixels.swap(job_.pixels);
      job.stride = job_.stride;
      job.pts_us = job_.pts_us;
      job_ready_ = false;
    }
    std::vector<ReadyPacket> produced;
    Status status = Status::Internal;
    Status collect_status = Status::Ok;
    int retries = 0;
    for (;;) {
      {
        std::lock_guard<std::mutex> inner_lock(inner_mu_);
        status = inner_->Encode(MakeSpan(job.pixels.data(), job.pixels.size()), job.stride,
                                job.pts_us);
        if (IsOk(status) || (status == Status::Busy && retries < 5)) {
          const Status collected = CollectLocked(&produced);
          if (!IsOk(collected) && IsOk(collect_status)) {
            collect_status = collected;
          }
        }
      }
      if (status != Status::Busy || retries >= 5) {
        break;
      }
      // Busy 重试的睡眠必须在 inner_mu_ 之外（NYCD-511 L4）：持锁睡 1ms 在 Win11
      // 合并睡眠下可能长达 ~80ms，会把 Configure/RequestKeyframe/Shutdown 一起堵住。
      ++retries;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (!IsOk(status)) {
        pending_error_ = status;
      } else if (!IsOk(collect_status)) {
        pending_error_ = collect_status;
      }
      for (ReadyPacket& packet : produced) {
        ready_.push_back(std::move(packet));
      }
      busy_.store(false, std::memory_order_release);
      if (!job_ready_) {
        job_.pixels.swap(job.pixels);
      }
    }
  }
  busy_.store(false, std::memory_order_release);
}

Status AsyncVideoEncoder::TakePacket(EncodedPacket* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (inner_ == nullptr) {
    return Status::Internal;
  }
  std::lock_guard<std::mutex> lock(mu_);
  if (shutdown_) {
    return Status::Internal;
  }
  if (ready_.empty()) {
    if (!IsOk(pending_error_)) {
      const Status error = pending_error_;
      pending_error_ = Status::Ok;
      return error;
    }
    return Status::NotFound;
  }
  delivered_ = std::move(ready_.front());
  ready_.pop_front();
  *out = EncodedPacket{};
  out->data = delivered_.bytes.empty() ? nullptr : delivered_.bytes.data();
  out->size = delivered_.bytes.size();
  out->keyframe = delivered_.keyframe;
  out->pts_us = delivered_.pts_us;
  out->frame_id = delivered_.frame_id;
  out->nals = delivered_.nals;
  out->has_sps_pps = delivered_.has_sps_pps;
  return Status::Ok;
}

Status AsyncVideoEncoder::SetTargetBitrate(std::uint32_t kbps) {
  if (inner_ == nullptr) {
    return Status::InvalidArgument;
  }
  if (shutdown_.load()) {
    return Status::Internal;
  }
  std::lock_guard<std::mutex> lock(inner_mu_);
  return inner_->SetTargetBitrate(kbps);
}

Status AsyncVideoEncoder::RequestKeyframe() {
  if (inner_ == nullptr) {
    return Status::InvalidArgument;
  }
  if (shutdown_.load()) {
    return Status::Internal;
  }
  std::lock_guard<std::mutex> lock(inner_mu_);
  return inner_->RequestKeyframe();
}

EncoderKind AsyncVideoEncoder::kind() const {
  return inner_ != nullptr ? inner_->kind() : EncoderKind::None;
}

EncoderCaps AsyncVideoEncoder::caps() const {
  if (inner_ == nullptr) {
    return EncoderCaps{};
  }
  std::lock_guard<std::mutex> lock(inner_mu_);
  return inner_->caps();
}

void AsyncVideoEncoder::Shutdown() {
  if (inner_ == nullptr) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (shutdown_.exchange(true)) {
      return;
    }
    stop_ = true;
    job_ready_ = false;
    cv_.notify_all();
  }
  if (worker_.joinable()) {
    worker_.join();
  }
  std::lock_guard<std::mutex> lock(inner_mu_);
  inner_->Shutdown();
  std::lock_guard<std::mutex> clear(mu_);
  ready_.clear();
  delivered_ = ReadyPacket{};
  pending_error_ = Status::Ok;
  busy_.store(false, std::memory_order_release);
}

}  // namespace media
}  // namespace nycdesk
