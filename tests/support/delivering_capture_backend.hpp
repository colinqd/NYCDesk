// 「捕获后端在 GPU 上自己把裁剪 + 缩放做完」的假后端（NYCD-151）。
//
// 现场（2026-12-05）：Android 主控经中继连 Windows，GDI 捕获。缩放/拖动之后读数写着
// `整帧 572×1080 → 572×1080`，同一行又写着 `ack桌面 572×1080 ≠ 618` —— 也就是说
// ack 的 source == crop，而那一帧本身只有 572 宽。这条形态只在**后端交付的已经是
// 裁剪后的那一块**时才现形：会话层拿 `frame_width`（= 交付尺寸）当了桌面尺寸。
//
// 为什么必须用假后端，而不是改断言或用激励帧：`--stimulus-bmp` 与「本平台没有缩放后端」
// 两条路交付的都是整帧，那时 source 与桌面尺寸恰好相等，缺陷在断言里看不见
// （CREW：夹具与实现错在同一个假设上，单测会永远绿 —— NYCD-18）。
//
// 承诺与 product 的 WGC/GDI GPU 路径逐条对齐（interfaces.hpp 的 SetFrameGeometry）：
//   * 接受请求返回 Ok 之后，**每一帧**都已经是 region 裁 + out_* 的尺寸；
//   * 请求做不到时什么都不改，如实返回 NotSupported。
// 唯一的差别是像素内容：棋盘格，够让静止判定与缩放的输入都合法。

#ifndef NYCDESK_TESTS_DELIVERING_CAPTURE_BACKEND_HPP_
#define NYCDESK_TESTS_DELIVERING_CAPTURE_BACKEND_HPP_

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "frame_buffer_shape.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace test {

class DeliveringCaptureBackend final : public BufferBackedCaptureBackend {
 public:
  // source_* = 桌面的物理像素（后端拿它当"整帧"的尺寸）。
  DeliveringCaptureBackend(std::uint16_t source_width, std::uint16_t source_height)
      : source_width_(source_width), source_height_(source_height) {}

  // 报 WgcDisplay：本夹具代表的是 Windows 侧的 GPU 几何路径，报 X11Shm 会让日志把一条
  // 并不存在的 Linux 捕获路径写成现场。
  CaptureLevel level() const override { return CaptureLevel::WgcDisplay; }

  Status Init(const media::CaptureRequest& request) override {
    (void)request;
    if (source_width_ == 0 || source_height_ == 0) {
      return Status::InvalidArgument;
    }
    Paint(source_width_, source_height_);
    return Status::Ok;
  }

  Status Acquire(media::FrameBuffer* out) override {
    if (out == nullptr || buffer_.empty()) {
      // Init 之前取帧是调用方错，不是"暂时没有新帧"。
      return Status::InvalidArgument;
    }
    ++acquires_;
    AttachBuffer(out, buffer_, width_, height_, stride_);
    return Status::Ok;
  }

  // 几何请求：只认**能真的做到**的那一种（输出尺寸必须是正数）。
  Status SetFrameGeometry(const media::FrameGeometry& geometry) override {
    if (geometry.out_width == 0 || geometry.out_height == 0) {
      return Status::NotSupported;
    }
    geometry_ = geometry;
    applied_ = true;
    // 从此每一帧都是"裁剪 + 缩放后"的形状：宽高是 out_*，不是桌面。
    Paint(static_cast<std::uint16_t>(geometry.out_width),
          static_cast<std::uint16_t>(geometry.out_height));
    return Status::Ok;
  }

  void Shutdown() override { BufferBackedCaptureBackend::Shutdown(); }

  // 断言要先证"宿主真的在取帧"，否则"source 报对了"会被"什么都没跑"满足。
  std::uint32_t acquires() const { return acquires_; }

  // 几何请求是否真的被接受过（对照组：没接受时交付的仍是整帧）。
  bool geometry_applied() const { return applied_; }
  const media::FrameGeometry& geometry() const { return geometry_; }

 private:
  void Paint(std::uint16_t width, std::uint16_t height) {
    width_ = width;
    height_ = height;
    stride_ = static_cast<std::uint32_t>(width) * 4u;
    buffer_.assign(static_cast<std::size_t>(stride_) * height, 0u);
    PaintCheckerboard(buffer_, stride_, width, height);
  }

  std::uint16_t source_width_;
  std::uint16_t source_height_;
  std::uint16_t width_{0};
  std::uint16_t height_{0};
  std::uint32_t stride_{0};
  std::uint32_t acquires_{0};
  bool applied_{false};
  media::FrameGeometry geometry_{};
};

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_DELIVERING_CAPTURE_BACKEND_HPP_
