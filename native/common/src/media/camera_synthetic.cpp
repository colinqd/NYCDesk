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
// 四角标记离边缘的像素数：2px 足够让「贴边白框」单独占住最外一圈，
// 于是切掉 1px 与切掉一整块在画面上是两个不同的现象。
constexpr std::uint32_t kMarkerInset = 2;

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
  // 「这一帧有没有被裁」只能靠**角落参考点**判：屏幕上的像素被切掉 1px 与整帧被裁掉一角，
  // 在画面上都是"少了一点"，没有标记时谁也说不清少了多少。所以合成图画三样东西：
  //   1. 贴边的 1px 白框（最外圈）—— 只要哪条边被切 1px，那一整条就消失；
  //   2. 四角 2px 处的方块，四角颜色各不相同（红/绿/蓝/黄）—— 少了哪个角一眼就知道；
  //   3. 原有的横带与移动块（静止检测与帧间预测需要内容逐帧变化）。
  // 标记尺寸跟着帧宽缩放（帧宽/32），640x480 下是 20px，320x240 下是 10px。
  void PaintMarker(std::uint32_t x, std::uint32_t y, std::uint8_t* px) const {
    if (x == 0 || y == 0 || x + 1 == width_ || y + 1 == height_) {
      // 最外一圈白框：任一条边被切 1px，那一整条就没了。
      px[0] = 255;
      px[1] = 255;
      px[2] = 255;
      px[3] = 255;
      return;
    }
    const std::uint32_t size = MarkerSize();
    const std::uint32_t near = kMarkerInset;
    const std::uint32_t far_x = width_ - kMarkerInset - size;
    const std::uint32_t far_y = height_ - kMarkerInset - size;
    const bool left = x >= near && x < near + size;
    const bool right = x >= far_x && x < far_x + size;
    const bool top = y >= near && y < near + size;
    const bool bottom = y >= far_y && y < far_y + size;
    std::uint8_t bgr[3] = {0, 0, 0};
    bool marked = true;
    if (left && top) {
      bgr[2] = 255;  // 左上：红
    } else if (right && top) {
      bgr[1] = 255;  // 右上：绿
    } else if (left && bottom) {
      bgr[0] = 255;  // 左下：蓝
    } else if (right && bottom) {
      bgr[1] = 255;  // 右下：黄
      bgr[2] = 255;
    } else {
      marked = false;
    }
    if (!marked) {
      return;
    }
    px[0] = bgr[0];
    px[1] = bgr[1];
    px[2] = bgr[2];
    px[3] = 255;
  }

  std::uint32_t MarkerSize() const {
    return std::max<std::uint32_t>(8u, static_cast<std::uint32_t>(width_) / 32u);
  }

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
        PaintMarker(x, y, px);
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
