#include "frame_scaler_gdi.hpp"

#include "dib_bgra.hpp"

#include <windows.h>

#include <cstring>

namespace nycdesk {
namespace media {
namespace {

// 两条渲染路径（纯拷贝 / 滤波缩放）的尾部完全相同，抽出来只写一份。
void FillOutput(std::uint8_t* bits, std::uint32_t width, std::uint32_t height, FrameBuffer* out) {
  out->data = bits;
  out->stride = width * 4u;
  out->size = static_cast<std::size_t>(out->stride) * static_cast<std::size_t>(height);
  out->capacity = out->size;
  out->width = static_cast<std::uint16_t>(width);
  out->height = static_cast<std::uint16_t>(height);
  out->format = PixelFmt::BGRA8;
}

}  // namespace

GdiFrameScaler::~GdiFrameScaler() { Shutdown(); }

void GdiFrameScaler::Shutdown() {
  if (mem_dc_ != nullptr) {
    HDC dc = static_cast<HDC>(mem_dc_);
    if (old_bitmap_ != nullptr) {
      SelectObject(dc, static_cast<HBITMAP>(old_bitmap_));
      old_bitmap_ = nullptr;
    }
    DeleteDC(dc);
    mem_dc_ = nullptr;
  }
  if (bitmap_ != nullptr) {
    DeleteObject(static_cast<HBITMAP>(bitmap_));
    bitmap_ = nullptr;
    bits_ = nullptr;
  }
  width_ = 0;
  height_ = 0;
}

bool GdiFrameScaler::EnsureSurface(std::uint32_t width, std::uint32_t height) {
  if (mem_dc_ != nullptr && bits_ != nullptr && width == width_ && height == height_) {
    return true;
  }
  // 尺寸变了就得整块重建：DIB 的宽高在创建时定死，GDI 没有 resize。先把旧位图选回去，
  // 否则 DeleteObject 会因为"还被 DC 选着"而失败，泄漏一块每次重建累积的表面。
  if (bitmap_ != nullptr) {
    HDC dc = static_cast<HDC>(mem_dc_);
    if (old_bitmap_ != nullptr) {
      SelectObject(dc, static_cast<HBITMAP>(old_bitmap_));
      old_bitmap_ = nullptr;
    }
    DeleteObject(static_cast<HBITMAP>(bitmap_));
    bitmap_ = nullptr;
    bits_ = nullptr;
  }
  if (mem_dc_ == nullptr) {
    mem_dc_ = CreateCompatibleDC(nullptr);
    if (mem_dc_ == nullptr) {
      return false;
    }
  }
  BITMAPINFO info = TopDownBgraInfo(width, height);
  void* bits = nullptr;
  HBITMAP bitmap = CreateDIBSection(static_cast<HDC>(mem_dc_), &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (bitmap == nullptr || bits == nullptr) {
    if (bitmap != nullptr) {
      DeleteObject(bitmap);
    }
    return false;
  }
  old_bitmap_ = SelectObject(static_cast<HDC>(mem_dc_), bitmap);
  bitmap_ = bitmap;
  bits_ = static_cast<std::uint8_t*>(bits);
  width_ = width;
  height_ = height;
  return true;
}

Status GdiFrameScaler::Scale(const std::uint8_t* src, std::uint32_t src_width,
                             std::uint32_t src_height, std::uint32_t src_stride,
                             const SourceRegion& region, std::uint32_t out_width,
                             std::uint32_t out_height, FrameBuffer* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (src == nullptr || src_width == 0 || src_height == 0 || out_width == 0 || out_height == 0) {
    return Status::InvalidArgument;
  }
  if (src_stride < src_width * 4u) {
    return Status::InvalidArgument;
  }
  // 源矩形必须**完全**落在帧内：GDI 对越界的 xSrc/ySrc 不做裁剪，只会读到相邻行的字节，
  // 表现为画面斜着错位一条 —— 比直接失败难查得多。
  if (region.width == 0 || region.height == 0 || region.x >= src_width ||
      region.y >= src_height || region.width > src_width - region.x ||
      region.height > src_height - region.y) {
    return Status::InvalidArgument;
  }
  if (!EnsureSurface(out_width, out_height)) {
    return Status::IoError;
  }
  BITMAPINFO src_info = TopDownBgraInfo(src_width, src_height);
  HDC dc = static_cast<HDC>(mem_dc_);
  if (out_width == region.width && out_height == region.height) {
    // 1:1：逐行 memcpy，**不经过任何 GDI 光栅器**。
    //
    // 为什么不图省事用 SetDIBitsToDevice：它对 top-down DIB 的 StartScan/ySrc 语义在文档里
    // 是按"扫描行"描述的，实测（2026-12-01，3880x2160 源、800x600 子矩形）输出全黑而返回
    // 行数非 0 —— 一次静默的"成功但没写"。1:1 的验收判据是逐字节相同，任何语义不确定的
    // 路径都不能用；memcpy 是按定义精确的，也省掉一次 GDI 状态切换。
    const std::uint32_t row_bytes = region.width * 4u;
    for (std::uint32_t y = 0; y < region.height; ++y) {
      std::memcpy(bits_ + static_cast<std::size_t>(y) * row_bytes,
                  src + static_cast<std::size_t>(region.y + y) * src_stride +
                      static_cast<std::size_t>(region.x) * 4u,
                  row_bytes);
    }
    FillOutput(bits_, out_width, out_height, out);
    return Status::Ok;
  }
  // HALFTONE 做区域平均（文字在 3 倍下采样后还能认）；COLORONCOLOR 只丢像素。
  // SetBrushOrgEx 必须跟着调用：HALFTONE 的对齐原点会随 DC 保留，不归零会让每一帧
  // 的插值相位不同，表现为画面轻微"呼吸抖动"。
  SetStretchBltMode(dc, HALFTONE);
  SetBrushOrgEx(dc, 0, 0, nullptr);
  const int lines = StretchDIBits(dc, 0, 0, static_cast<int>(out_width), static_cast<int>(out_height),
                                  static_cast<int>(region.x), static_cast<int>(region.y),
                                  static_cast<int>(region.width), static_cast<int>(region.height),
                                  src, &src_info, DIB_RGB_COLORS, SRCCOPY);
  if (lines == 0 || lines == GDI_ERROR) {
    return Status::IoError;
  }
  FillOutput(bits_, out_width, out_height, out);
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
