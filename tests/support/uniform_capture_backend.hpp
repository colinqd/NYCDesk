// 「捕获链路交出来的画面是空的」的假后端（NYCD-133 的复现夹具）。
//
// 现场（NYCD-130 实测）：WSLg 的 rootless Xwayland 上 `XShmGetImage(root)` 回全零，产品抓到的
// 1920×1080 帧是 `mean=0 colors=1`（全黑）——而宿主报 `capture_degraded=0`、把这帧当「静止画面」
// 跳过（`video_static enter` + `frames=3 bytes=6232`），主控端收到的首帧也是全黑。
// 那不是 WSL 特例：显示器关掉、锁屏隐私屏、GPU 捕获半途失败都会给出同一只「合法但空」的帧。
//
// 为什么用注入后端而不是造一张全黑 BMP：`--stimulus-bmp` 在宿主里走的是**激励**分支
// （`capture` 恒为空、`from_stimulus=true`），那条路上「健康」的含义与真实捕获不同；而复现要的
// 恰恰是「捕获后端把帧交给会话层」这一跳。
//
// 为什么支持「先黑 N 帧、之后有内容」：只给单一颜色的后端覆盖不到「降级之后画面回来必须恢复」，
// 而那条判据才是「修法有没有把静止检测弄坏」的证据（CREW：没有坏东西的断言必须配好东西存在的断言）。

#ifndef NYCDESK_TESTS_UNIFORM_CAPTURE_BACKEND_HPP_
#define NYCDESK_TESTS_UNIFORM_CAPTURE_BACKEND_HPP_

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "frame_buffer_shape.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/interfaces.hpp"

namespace nycdesk {
namespace test {

// 前 N 帧画成什么。为什么这几种要放在同一只夹具里（NYCD-148）：它们都是「对端没有画面」
// 的不同形态，而**判据必须能分开报**——真全黑、暗到看不清、缓冲不合法三者的下一步处置
// 不同（等锁屏解开 / 换捕获后端 / 换捕获后端并拒绝编码），复制三份夹具只会让三处各自漂移。
enum class UniformFrameKind : std::uint8_t {
  kBlack,        // 全 0：WSLg 的 XShmGetImage 交出来的样子
  kContent,      // 8px 棋盘：有内容（对照）
  kDark,         // 全 0 + 顶部 3 行 luma 20：非黑占比过 2% 判据，但整屏平均 luma 只有 ~1
  kShortBuffer,  // 棋盘 + **size 只有一半**：缓冲装不下一帧（NoData），绝不能送编码器
};

class UniformCaptureBackend final : public BufferBackedCaptureBackend {
 public:
  // black_frames = 前多少次 Acquire 交出全黑帧；之后交出有内容的棋盘。
  UniformCaptureBackend(std::uint16_t width, std::uint16_t height, std::uint32_t black_frames)
      : UniformCaptureBackend(width, height, black_frames, UniformFrameKind::kBlack) {}

  // 前 odd_frames 帧画成 odd_kind，之后交给有内容的棋盘。
  UniformCaptureBackend(std::uint16_t width, std::uint16_t height, std::uint32_t odd_frames,
                        UniformFrameKind odd_kind)
      : width_(width), height_(height), black_frames_(odd_frames), odd_kind_(odd_kind) {}

  // 报 WgcDisplay：本夹具代表的是 Windows 侧的捕获后端（这个用例在 MinGW 的 ctest 里跑），
  // 用 X11Shm 会让日志把一条并不存在的 Linux 捕获路径写成现场。
  CaptureLevel level() const override { return CaptureLevel::WgcDisplay; }

  Status Init(const media::CaptureRequest& request) override {
    (void)request;
    if (width_ == 0 || height_ == 0) {
      return Status::InvalidArgument;
    }
    stride_ = static_cast<std::uint32_t>(width_) * 4u;
    buffer_.assign(static_cast<std::size_t>(stride_) * height_, 0u);
    filled_ = 0;
    return Status::Ok;
  }

  Status Acquire(media::FrameBuffer* out) override {
    if (out == nullptr || buffer_.empty()) {
      // Init 之前取帧是调用方错，不是"暂时没有新帧"：如实报错而不是给一张空图。
      return Status::InvalidArgument;
    }
    const bool odd = filled_ < black_frames_;
    Paint(odd ? odd_kind_ : UniformFrameKind::kContent);
    ++filled_;
    AttachBuffer(out, buffer_, width_, height_, stride_);
    if (odd && odd_kind_ == UniformFrameKind::kShortBuffer) {
      // 只把**声明的长度**砍一半：内存还在，所以「越界读」是产品自己的事，夹具不替它兜住。
      out->size = buffer_.size() / 2u;
    }
    return Status::Ok;
  }

  // 宿主到底拉了多少帧。断言要先证「宿主真的在取帧」，否则"没有降级日志"会被
  // "什么都没跑"满足（CREW：空断言与真断言长得一样）。
  std::uint32_t acquires() const { return filled_; }

 private:
  // 黑 = 全 0（与 WSLg 上 XShmGetImage 交出来的一模一样）；有内容 = 8px 棋盘，
  // 一半像素 luma 0、一半 255（非黑占比 50%，离判据最远的一侧，不会被判黑）。
  void Paint(UniformFrameKind kind) {
    std::memset(buffer_.data(), 0, buffer_.size());
    if (kind == UniformFrameKind::kBlack) {
      return;
    }
    if (kind == UniformFrameKind::kDark) {
      // 3/64 = 4.7% 的行是 luma 20 的灰（高于判据 2%，所以 UniformBlack 判不出来），
      // 其余全黑 —— 整屏平均 luma ≈ 0.94，远低于 kUnreadableLumaMean。
      const std::uint16_t rows = static_cast<std::uint16_t>(height_ / 21u + 1u);
      for (std::uint16_t y = 0; y < rows && y < height_; ++y) {
        std::uint8_t* row = buffer_.data() + static_cast<std::size_t>(y) * stride_;
        for (std::uint16_t x = 0; x < width_; ++x) {
          std::uint8_t* pixel = row + static_cast<std::size_t>(x) * 4u;
          pixel[0] = 20u;
          pixel[1] = 20u;
          pixel[2] = 20u;
          pixel[3] = 0xFFu;
        }
      }
      return;
    }
    for (std::uint16_t y = 0; y < height_; ++y) {
      std::uint8_t* row = buffer_.data() + static_cast<std::size_t>(y) * stride_;
      for (std::uint16_t x = 0; x < width_; ++x) {
        const bool lit = ((x / 8u) + (y / 8u)) % 2u == 0u;
        const std::uint8_t value = lit ? 0xFFu : 0x00u;
        std::uint8_t* pixel = row + static_cast<std::size_t>(x) * 4u;
        pixel[0] = value;  // B
        pixel[1] = value;  // G
        pixel[2] = value;  // R
        pixel[3] = 0xFFu;
      }
    }
  }

  std::uint16_t width_{0};
  std::uint16_t height_{0};
  std::uint32_t black_frames_{0};
  UniformFrameKind odd_kind_{UniformFrameKind::kBlack};
  std::uint32_t stride_{0};
  std::uint32_t filled_{0};
};

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_UNIFORM_CAPTURE_BACKEND_HPP_
