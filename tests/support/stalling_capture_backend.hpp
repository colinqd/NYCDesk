// 「采集调用卡住不返回」的假后端（NYCD-134 的红证据夹具）。
//
// 现场：NYCD-132 在限速 400 kbps 的一轮里实测到一整拍 7–9 秒的完全停顿，日志里只有
// `video_stall silent_ms=9050 level=wgc` —— **后端名被当成了证据**，而那次停顿的计时区间里
// 一个采集调用都没有（见 reports/NYCD-134.md §1）。
//
// 所以新判据（单拍 p99 ≤ 100 ms、max ≤ 250 ms）必须先用一只"按命令卡住"的后端证明它会红：
//   * 卡 2 秒 → 断言红，且红在 `host_slow_loop` 的 `dur_us` 上而不是 `pump_us` 上；
//   * 不卡   → 断言绿（否则这条判据只是"永远红"）。
//
// 两个模式各自对应修法的一侧：
//   * StallFor(ms)：模拟一级后端自己在驱动里无限等（我们改不动的 WinRT 调用就是这样）；
//   * FailAfter(n, Status::Busy)：模拟后端把无限等待改成有界等待之后的回报 ——
//     会话层据此降档，打 `capture_fallback from=<level> reason=acquire_timeout to=<next>`。

#ifndef NYCDESK_TESTS_STALLING_CAPTURE_BACKEND_HPP_
#define NYCDESK_TESTS_STALLING_CAPTURE_BACKEND_HPP_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace test {

class StallingCaptureBackend final : public media::CaptureBackend {
 public:
  StallingCaptureBackend(std::uint16_t width, std::uint16_t height) : width_(width), height_(height) {}

  // 每次 Acquire 先卡 ms 毫秒（0 = 不卡）。
  void StallFor(std::uint32_t ms) { stall_ms_ = ms; }
  // 前 ok_frames 次 Acquire 交帧，之后一律返回 status（用 Status::Busy 验降档）。
  void FailAfter(std::uint32_t ok_frames, Status status) {
    ok_frames_ = ok_frames;
    fail_status_ = status;
  }

  CaptureLevel level() const override { return level_; }

  Status Init(const media::CaptureRequest& request) override {
    level_ = request.preferred;  // 宿主按阶梯逐级 Init：级别名要跟着变，日志才对得上
    stride_ = static_cast<std::uint32_t>(width_) * 4u;
    buffer_.assign(static_cast<std::size_t>(stride_) * height_, 0x7Fu);
    acquires_ = 0;
    failed_ = false;
    return width_ == 0 || height_ == 0 ? Status::InvalidArgument : Status::Ok;
  }

  Status Acquire(media::FrameBuffer* out) override {
    if (out == nullptr || buffer_.empty()) {
      return Status::InvalidArgument;
    }
    if (stall_ms_ > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(stall_ms_));
    }
    ++acquires_;
    ++acquires_total_;
    if (fail_status_ != Status::Ok && (failed_ || acquires_ > ok_frames_)) {
      // 一旦进了失败就**不再"好起来"**：真实后端超时之后那一级仍然是坏的，
      // 而"失败两帧又成功两帧"会把宿主拖进反复降档，日志也不是要验的那个形状。
      failed_ = true;
      return fail_status_;
    }
    *out = media::FrameBuffer{};
    out->data = buffer_.data();
    out->capacity = buffer_.size();
    out->size = buffer_.size();
    out->width = width_;
    out->height = height_;
    out->stride = stride_;
    out->format = PixelFmt::BGRA8;
    return Status::Ok;
  }

  void Release(media::FrameBuffer* frame) override {
    if (frame != nullptr) {
      *frame = media::FrameBuffer{};
    }
  }

  std::vector<DisplayInfo> EnumerateDisplays() const override { return {}; }
  void Shutdown() override { buffer_.clear(); }

  // 当前这一代（最近一次 Init 之后）的取帧次数。
  std::uint32_t acquires() const { return acquires_; }
  // 跨代累计：宿主每降一档都会重新 Init，只数当前代会把"已经取过几帧"数丢。
  std::uint32_t acquires_total() const { return acquires_total_; }

 private:
  std::uint16_t width_{0};
  std::uint16_t height_{0};
  std::uint32_t stride_{0};
  std::uint32_t stall_ms_{0};
  std::uint32_t ok_frames_{0};
  Status fail_status_{Status::Ok};
  bool failed_{false};
  std::uint32_t acquires_{0};
  std::uint32_t acquires_total_{0};
  CaptureLevel level_{CaptureLevel::WgcDisplay};
  std::vector<std::uint8_t> buffer_;
};

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_STALLING_CAPTURE_BACKEND_HPP_
