// viewer 契约的 **offscreen 参考实现**（W1.5）。
//
// 它不是为了生产环境：真实平台层应当用 D3D11 共享纹理 / GL FBO / Android Surface。
// 它的价值是让双向会话与门禁在**没有 GPU、没有窗口、没有手机**的机器上可测：
// 每帧解码结果按顺序落成 BMP，断言可以逐帧比对颜色/尺寸/顺序。
//
// 约定：
//   * 文件名 `<output_dir>/frame_<stream_id>_<frame_id>.bmp`；
//   * frame_id 从 1 开始，按 Present 调用顺序递增（FrameBuffer 暂无 frame_id 字段，
//     参考实现用它自己的呈现序号，且**只**代表"第几帧被呈现"）；
//   * 像素格式固定 BGRA8（与 bmp.hpp 的写出口径一致），其他格式返回 NotSupported，
//     不偷偷转换——转换失败/格式错位在回放断言里最难查。

#include <cstddef>
#include <filesystem>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "nycdesk/media/bmp.hpp"
#include "nycdesk/media/viewer.hpp"

namespace nycdesk {
namespace media {
namespace {

class OffscreenRenderer final : public VideoRenderer {
 public:
  explicit OffscreenRenderer(std::filesystem::path output_dir) : output_dir_(std::move(output_dir)) {}

  ~OffscreenRenderer() override { Shutdown(); }

  Status Init(const RenderTarget& target) override {
    if (shutdown_) {
      return Status::InvalidArgument;  // Shutdown 之后不得复活
    }
    std::error_code error;
    std::filesystem::create_directories(output_dir_, error);
    if (error) {
      return Status::IoError;
    }
    target_ = target;
    initialized_ = true;
    return Status::Ok;
  }

  Status Present(const FrameBuffer& decoded) override {
    if (!initialized_ || shutdown_) {
      return Status::InvalidArgument;
    }
    if (decoded.format != PixelFmt::BGRA8) {
      return Status::NotSupported;
    }
    if (decoded.width == 0 || decoded.height == 0) {
      return Status::InvalidArgument;
    }
    const std::size_t needed =
        static_cast<std::size_t>(decoded.width) * static_cast<std::size_t>(decoded.height) * 4u;
    if (decoded.data == nullptr || decoded.size < needed) {
      return Status::InvalidArgument;
    }

    std::vector<std::uint8_t> pixels(decoded.data, decoded.data + needed);
    const std::filesystem::path path = output_dir_ / FileName();
    const Status status = WriteBmpBgra32(path.string(), pixels, decoded.width, decoded.height);
    if (!IsOk(status)) {
      return status;
    }
    ++presented_;
    return Status::Ok;
  }

  Status Resize(std::uint16_t width, std::uint16_t height) override {
    if (shutdown_ || width == 0 || height == 0) {
      return Status::InvalidArgument;
    }
    target_.width = width;
    target_.height = height;
    return Status::Ok;
  }

  void Shutdown() override {
    // 幂等：会话层会在 BYE / 通道 Closed / 析构三处都调一次。
    shutdown_ = true;
    initialized_ = false;
  }

 private:
  std::string FileName() const {
    const std::uint64_t frame_id = presented_ + 1u;
    return "frame_" + std::to_string(target_.stream_id) + "_" + std::to_string(frame_id) + ".bmp";
  }

  std::filesystem::path output_dir_;
  RenderTarget target_{};
  bool initialized_{false};
  bool shutdown_{false};
  std::uint64_t presented_{0};
};

}  // namespace

// 注意：这里**不定义** CreateVideoRenderer —— 那是平台层导出符号（与
// CreateMediaEngine 同一纪律）。common 只提供参考实现，避免链接时与真实平台
// 实现撞符号，也避免有人误以为 common 里已经有可用的渲染器。
Status CreateOffscreenVideoRenderer(const std::string& output_dir, VideoRenderer** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  if (output_dir.empty()) {
    return Status::InvalidArgument;
  }
  auto* renderer = new (std::nothrow) OffscreenRenderer(std::filesystem::path(output_dir));
  if (renderer == nullptr) {
    return Status::Internal;
  }
  *out = renderer;
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
