// 合成摄像头：没有镜头的机器（CI / 服务器 / 临时机器）也能端到端验证第二路流。
//
// 为什么它属于 common 而不是测试目录：宿主用 `--camera-synthetic` 显式选择它，走的是
// **产品路径**（同一份 CameraBackend 接口、同一条默认拒绝的同意判定、同一份编码与优先级
// 逻辑）。测试注入点放在这里就能把「摄像头能不能出画面」整条链验完，而不需要给采集层
// 开一个测试专用的旁路 —— 那种旁路迟早会在生产构建里存在。
//
// 画面刻意**逐帧变化**（移动的亮块 + 帧号格）：静止检测会跳掉不变化的帧，一张固定图
// 会让「15fps 稳定」这条验收量出来的是 0。

#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

#include "nycdesk/media/camera.hpp"

namespace nycdesk {
namespace media {
namespace {

// 合成设备的标识：带 `synthetic:` 前缀，主控端与日志里一眼能认出这不是真摄像头。
constexpr const char* kSyntheticId = "synthetic:pattern";
constexpr const char* kSyntheticName = "Synthetic camera (NYCDesk)";

class SyntheticCameraBackend final : public CameraBackend {
 public:
  Status Enumerate(std::vector<CameraDeviceInfo>* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    CameraDeviceInfo device;
    device.camera_id = kSyntheticId;
    device.name = kSyntheticName;
    device.formats = {{320, 240, 30}, {640, 480, 30}, {1280, 720, 30}};
    out->assign(1, device);
    return Status::Ok;
  }

  Status Start(const CameraRequest& request, CameraFormatInfo* actual,
               CameraStartOutcome* outcome) override {
    if (actual == nullptr || outcome == nullptr) {
      return Status::InvalidArgument;
    }
    if (running_) {
      return Status::InvalidArgument;
    }
    std::vector<CameraDeviceInfo> devices;
    (void)Enumerate(&devices);
    if (!request.camera_id.empty() && request.camera_id != kSyntheticId) {
      *outcome = CameraStartOutcome::NoDevice;
      return Status::NotFound;
    }
    const CameraFormatInfo format = ClampCameraFormat(devices.front(), request.width,
                                                     request.height);
    width_ = format.width;
    height_ = format.height;
    fps_ = std::max<std::uint16_t>(1, std::min<std::uint16_t>(format.max_fps, request.fps));
    stride_ = static_cast<std::uint32_t>(width_) * 4u;
    buffer_.assign(static_cast<std::size_t>(stride_) * height_, 0);
    next_emit_us_ = 0;
    running_ = true;
    *actual = format;
    *outcome = CameraStartOutcome::Started;
    return Status::Ok;
  }

  Status Acquire(FrameBuffer* out) override {
    if (out == nullptr) {
      return Status::InvalidArgument;
    }
    if (!running_) {
      return Status::Internal;
    }
    const std::uint64_t now_us = NowUs();
    if (next_emit_us_ != 0 && now_us < next_emit_us_) {
      return Status::NotFound;  // 还没到下一拍：与真实设备的「这一拍没有新帧」同一条语义
    }
    next_emit_us_ = now_us + 1000000ull / static_cast<std::uint64_t>(fps_);
    Paint(now_us);
    *out = MakeCameraFrameBuffer(buffer_.data(), buffer_.size(), width_, height_, stride_, now_us);
    return Status::Ok;
  }

  void Release(FrameBuffer* frame) override {
    if (frame != nullptr) {
      frame->data = nullptr;
      frame->size = 0;
    }
  }

  Status Stop() override {
    running_ = false;
    next_emit_us_ = 0;
    return Status::Ok;
  }

  bool running() const override { return running_; }

 private:
  static std::uint64_t NowUs() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
  }

  // 移动的亮块 + 帧号格：内容逐帧不同，编码器有真实的帧间预测工作要做。
  void Paint(std::uint64_t now_us) {
    const std::uint32_t motion = static_cast<std::uint32_t>((now_us / 20000ull) % width_);
    const std::uint32_t block = std::max<std::uint32_t>(8u, width_ / 16u);
    for (std::uint32_t y = 0; y < height_; ++y) {
      std::uint8_t* row = buffer_.data() + static_cast<std::size_t>(y) * stride_;
      const bool band = (y / 32u) % 2u == 0;
      for (std::uint32_t x = 0; x < width_; ++x) {
        const bool lit = x >= motion && x < motion + block && y >= height_ / 3u &&
                         y < height_ / 3u + block;
        std::uint8_t* px = row + x * 4u;
        const std::uint8_t base = band ? 40 : 96;
        px[0] = lit ? 32 : base;                                  // B
        px[1] = lit ? 200 : static_cast<std::uint8_t>(base + 24);  // G
        px[2] = lit ? 240 : base;                                 // R
        px[3] = 255;
      }
    }
  }

  bool running_{false};
  std::uint16_t width_{640};
  std::uint16_t height_{480};
  std::uint16_t fps_{15};
  std::uint32_t stride_{0};
  std::vector<std::uint8_t> buffer_;
  std::uint64_t next_emit_us_{0};
};

}  // namespace

Status CreateSyntheticCameraBackend(CameraBackend** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = new SyntheticCameraBackend();
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
