// 异步编码包装（NYCD-506 P1）：宿主会话循环不被 1080p 软编堵住。
//
// 判据用一只「Encode 会睡 120ms」的假编码器：包装层 Encode 必须立即返回（只拷贝入队），
// 会话线程可以继续跑；包由 worker 产出后 TakePacket 取到；worker 在编时再 Encode 返回
// Busy；worker 失败通过 TakePacket 的错误暴露给宿主重建编码器。

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <thread>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/async_encoder.hpp"
#include "nycdesk/media/encoder.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::IsOk;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::media::AsyncVideoEncoder;
using nycdesk::media::EncoderCaps;
using nycdesk::media::EncoderConfig;
using nycdesk::media::EncoderKind;
using nycdesk::media::EncodedPacket;
using nycdesk::media::VideoEncoder;

class SlowEncoder final : public VideoEncoder {
 public:
  explicit SlowEncoder(int delay_ms, bool fail = false) : delay_ms_(delay_ms), fail_(fail) {}

  Status Configure(const EncoderConfig& config) override {
    config_ = config;
    return Status::Ok;
  }
  Status Encode(ByteSpan bgra, std::uint32_t stride, std::uint64_t pts_us) override {
    if (fail_) {
      return Status::Internal;
    }
    if (bgra.data == nullptr || stride == 0) {
      return Status::InvalidArgument;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms_));
    pending_.push_back(EncodedPacket{});
    EncodedPacket& packet = pending_.back();
    bytes_.push_back(std::vector<std::uint8_t>(bgra.data, bgra.data + bgra.size));
    packet.data = bytes_.back().data();
    packet.size = bytes_.back().size();
    packet.keyframe = keyframe_requested_.exchange(false) || !emitted_;
    packet.pts_us = pts_us;
    packet.frame_id = next_id_++;
    packet.nals = 1;
    packet.has_sps_pps = packet.keyframe;
    emitted_ = true;
    return Status::Ok;
  }
  Status TakePacket(EncodedPacket* out) override {
    if (pending_.empty()) {
      return Status::NotFound;
    }
    *out = pending_.front();
    pending_.pop_front();
    return Status::Ok;
  }
  Status SetTargetBitrate(std::uint32_t kbps) override {
    bitrate_ = kbps;
    return Status::Ok;
  }
  Status RequestKeyframe() override {
    keyframe_requested_.store(true);
    ++requests_;
    return Status::Ok;
  }
  EncoderKind kind() const override { return EncoderKind::MfSoftware; }
  EncoderCaps caps() const override {
    EncoderCaps caps{};
    caps.h264 = true;
    caps.max_width = config_.width;
    caps.max_height = config_.height;
    return caps;
  }
  void Shutdown() override { shutdown_ = true; }

  bool shutdown_{false};
  std::uint32_t bitrate_{0};
  int requests_{0};

 private:
  int delay_ms_{0};
  bool fail_{false};
  EncoderConfig config_{};
  std::deque<EncodedPacket> pending_;
  std::deque<std::vector<std::uint8_t>> bytes_;
  std::atomic<bool> keyframe_requested_{false};
  bool emitted_{false};
  std::uint32_t next_id_{0};
};

bool WaitForPacket(VideoEncoder* encoder, EncodedPacket* out, int timeout_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    const Status taken = encoder->TakePacket(out);
    if (taken == Status::Ok) {
      return true;
    }
    if (taken != Status::NotFound) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return false;
}

std::vector<std::uint8_t> FrameBytes() { return std::vector<std::uint8_t>(64u * 64u * 4u, 0x5Au); }

}  // namespace

TEST(async_encoder_enqueue_is_nonblocking_and_delivers_packet) {
  auto* slow = new SlowEncoder(120);
  AsyncVideoEncoder encoder(slow);
  EncoderConfig config{};
  config.width = 64;
  config.height = 64;
  config.fps = 30;
  config.target_bitrate_kbps = 1000;
  config.max_bitrate_kbps = 1500;
  config.keyframe_interval = 30;
  CHECK(IsOk(encoder.Configure(config)));

  const std::vector<std::uint8_t> frame = FrameBytes();
  const auto started = std::chrono::steady_clock::now();
  const Status first = encoder.Encode(MakeSpan(frame.data(), frame.size()), 64u * 4u, 1234);
  const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - started)
                              .count();
  CHECK_EQ(static_cast<int>(first), static_cast<int>(Status::Ok));
  // 120ms 的编码不能发生在会话线程上：Enqueue 只做一次拷贝。
  CHECK(elapsed_ms < 60);
  CHECK(encoder.busy());
  // 上一帧还在编：第二帧必须明确 Busy，而不是排进无界队列。
  CHECK_EQ(static_cast<int>(encoder.Encode(MakeSpan(frame.data(), frame.size()), 64u * 4u, 2234)),
           static_cast<int>(Status::Busy));

  EncodedPacket packet{};
  CHECK(WaitForPacket(&encoder, &packet, 2000));
  CHECK_EQ(packet.size, frame.size());
  CHECK_EQ(packet.pts_us, static_cast<std::uint64_t>(1234));
  CHECK(packet.keyframe);  // 首包必须是 IDR
  CHECK(!encoder.busy());

  // RequestKeyframe 转发给内部编码器，并作用于下一帧。
  CHECK(IsOk(encoder.RequestKeyframe()));
  CHECK_EQ(slow->requests_, 1);
  CHECK(IsOk(encoder.Encode(MakeSpan(frame.data(), frame.size()), 64u * 4u, 3234)));
  EncodedPacket second{};
  CHECK(WaitForPacket(&encoder, &second, 2000));
  CHECK(second.keyframe);
  CHECK_EQ(second.pts_us, static_cast<std::uint64_t>(3234));

  CHECK(IsOk(encoder.SetTargetBitrate(700)));
  CHECK_EQ(slow->bitrate_, static_cast<std::uint32_t>(700));
  encoder.Shutdown();
  CHECK(slow->shutdown_);
  CHECK_EQ(static_cast<int>(encoder.Encode(MakeSpan(frame.data(), frame.size()), 64u * 4u, 4234)),
           static_cast<int>(Status::Internal));
}

TEST(async_encoder_worker_failure_surfaces_on_take_packet) {
  auto* slow = new SlowEncoder(1, /*fail=*/true);
  AsyncVideoEncoder encoder(slow);
  EncoderConfig config{};
  config.width = 64;
  config.height = 64;
  config.fps = 30;
  config.target_bitrate_kbps = 1000;
  config.max_bitrate_kbps = 1500;
  config.keyframe_interval = 30;
  CHECK(IsOk(encoder.Configure(config)));
  const std::vector<std::uint8_t> frame = FrameBytes();
  CHECK(IsOk(encoder.Encode(MakeSpan(frame.data(), frame.size()), 64u * 4u, 1)));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
  Status taken = Status::NotFound;
  EncodedPacket ignored{};
  while (std::chrono::steady_clock::now() < deadline) {
    taken = encoder.TakePacket(&ignored);
    if (taken != Status::NotFound) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK_EQ(static_cast<int>(taken), static_cast<int>(Status::Internal));
  encoder.Shutdown();
}
