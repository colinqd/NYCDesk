// CPU 渲染器实现：NV12 → RGBA8（转换公式在 common 的 Nv12ToRgba）。
//
// 只接受 NV12 与 BGRA8/RGBA8 三种输入：解码器给什么就转什么，不做「猜格式」。
// 未知格式一律 NotSupported —— 静默当成 BGRA 会把 NV12 的一半字节当像素显示出来，
// 那种画面看起来像"花屏"，排查方向会跑偏到编码器。

#include "render_cpu.hpp"

#include <cstring>
#include <mutex>
#include <new>
#include <vector>

#include "nycdesk/media/color_convert.hpp"

namespace nycdesk {
namespace linux_media {
namespace {

void BgraToRgbaInPlace(std::uint8_t* data, std::size_t pixels) {
  for (std::size_t index = 0; index < pixels; ++index) {
    std::uint8_t* pixel = data + index * 4u;
    const std::uint8_t blue = pixel[0];
    pixel[0] = pixel[2];
    pixel[2] = blue;
  }
}

}  // namespace

struct CpuVideoRenderer::Impl {
  mutable std::mutex mutex;
  std::vector<std::uint8_t> rgba;
  std::uint32_t width{0};
  std::uint32_t height{0};
  std::uint32_t stride{0};
  std::uint64_t sequence{0};
  std::uint64_t timestamp_us{0};
  std::uint64_t presented{0};
  bool initialized{false};
  bool shutdown{false};
};

CpuVideoRenderer::CpuVideoRenderer() : impl_(std::make_unique<Impl>()) {}

CpuVideoRenderer::~CpuVideoRenderer() = default;

Status CpuVideoRenderer::Init(const media::RenderTarget& target) {
  (void)target;  // CPU 路径没有原生句柄：目标尺寸由解码帧自己决定
  std::lock_guard<std::mutex> guard(impl_->mutex);
  impl_->initialized = true;
  impl_->shutdown = false;
  return Status::Ok;
}

Status CpuVideoRenderer::Present(const media::FrameBuffer& decoded) {
  if (decoded.data == nullptr || decoded.width == 0 || decoded.height == 0) {
    return Status::InvalidArgument;
  }
  std::vector<std::uint8_t> converted;
  std::uint32_t width = decoded.width;
  std::uint32_t height = decoded.height;
  std::uint32_t stride = width * 4u;

  switch (decoded.format) {
    case PixelFmt::NV12: {
      // 奇数尺寸在 NV12 里没有定义：向下取偶（与 common 的 BgraToNv12 同一规则）。
      width &= ~1u;
      height &= ~1u;
      if (width == 0 || height == 0) {
        return Status::InvalidArgument;
      }
      stride = width * 4u;
      converted.resize(static_cast<std::size_t>(stride) * height);
      const Status converted_status =
          media::Nv12ToRgba(ByteSpan{decoded.data, decoded.size}, decoded.stride, width, height,
                            converted.data(), converted.size(), stride);
      if (!IsOk(converted_status)) {
        return converted_status;
      }
      break;
    }
    case PixelFmt::BGRA8:
    case PixelFmt::RGBA8: {
      const std::uint32_t source_stride = decoded.stride == 0 ? width * 4u : decoded.stride;
      if (source_stride < width * 4u ||
          decoded.size < static_cast<std::size_t>(source_stride) * height) {
        return Status::InvalidArgument;
      }
      converted.resize(static_cast<std::size_t>(stride) * height);
      for (std::uint32_t row = 0; row < height; ++row) {
        std::memcpy(converted.data() + static_cast<std::size_t>(row) * stride,
                    decoded.data + static_cast<std::size_t>(row) * source_stride, stride);
      }
      if (decoded.format == PixelFmt::BGRA8) {
        BgraToRgbaInPlace(converted.data(), static_cast<std::size_t>(width) * height);
      }
      break;
    }
    default:
      return Status::NotSupported;
  }

  std::lock_guard<std::mutex> guard(impl_->mutex);
  if (impl_->shutdown) {
    return Status::IoError;
  }
  impl_->rgba = std::move(converted);
  impl_->width = width;
  impl_->height = height;
  impl_->stride = stride;
  impl_->timestamp_us = decoded.timestamp_us;
  ++impl_->sequence;
  ++impl_->presented;
  return Status::Ok;
}

Status CpuVideoRenderer::Resize(std::uint16_t width, std::uint16_t height) {
  (void)width;
  (void)height;
  // CPU 路径的尺寸跟着解码帧走：Resize 只是把「预期尺寸」丢掉，不预分配。
  return Status::Ok;
}

void CpuVideoRenderer::Shutdown() {
  std::lock_guard<std::mutex> guard(impl_->mutex);
  impl_->shutdown = true;
  impl_->initialized = false;
  impl_->rgba.clear();
  impl_->sequence = 0;
}

Status CpuVideoRenderer::CopyLatestFrame(std::uint8_t* out, std::size_t capacity, CpuFrameInfo* info) const {
  std::lock_guard<std::mutex> guard(impl_->mutex);
  if (info != nullptr) {
    info->width = impl_->width;
    info->height = impl_->height;
    info->stride = impl_->stride;
    info->sequence = impl_->sequence;
    info->timestamp_us = impl_->timestamp_us;
  }
  if (impl_->sequence == 0) {
    return Status::NotFound;
  }
  if (out == nullptr || capacity == 0) {
    return Status::Ok;  // 只问尺寸
  }
  if (capacity < impl_->rgba.size()) {
    return Status::InvalidArgument;
  }
  std::memcpy(out, impl_->rgba.data(), impl_->rgba.size());
  return Status::Ok;
}

std::uint64_t CpuVideoRenderer::frames_presented() const {
  std::lock_guard<std::mutex> guard(impl_->mutex);
  return impl_->presented;
}

}  // namespace linux_media

namespace media {

// 平台唯一导出符号（viewer.hpp）。Linux 只有 CPU 这一条路，见 render_cpu.hpp 文件头。
Status CreateVideoRenderer(VideoRenderer** out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = nullptr;
  linux_media::CpuVideoRenderer* renderer = new (std::nothrow) linux_media::CpuVideoRenderer();
  if (renderer == nullptr) {
    return Status::Internal;
  }
  *out = renderer;
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
