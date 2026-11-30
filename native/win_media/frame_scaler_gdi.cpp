#include "frame_scaler_gdi.hpp"

#include "dib_bgra.hpp"

#include <windows.h>

namespace nycdesk {
namespace media {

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
                             std::uint32_t out_width, std::uint32_t out_height, FrameBuffer* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (src == nullptr || src_width == 0 || src_height == 0 || out_width == 0 || out_height == 0) {
    return Status::InvalidArgument;
  }
  if (src_stride < src_width * 4u) {
    return Status::InvalidArgument;
  }
  if (!EnsureSurface(out_width, out_height)) {
    return Status::IoError;
  }
  BITMAPINFO src_info = TopDownBgraInfo(src_width, src_height);
  HDC dc = static_cast<HDC>(mem_dc_);
  // HALFTONE 做区域平均（文字在 3 倍下采样后还能认）；COLORONCOLOR 只丢像素。
  // SetBrushOrgEx 必须跟着调用：HALFTONE 的对齐原点会随 DC 保留，不归零会让每一帧
  // 的插值相位不同，表现为画面轻微"呼吸抖动"。
  SetStretchBltMode(dc, HALFTONE);
  SetBrushOrgEx(dc, 0, 0, nullptr);
  const int lines = StretchDIBits(dc, 0, 0, static_cast<int>(out_width), static_cast<int>(out_height),
                                  0, 0, static_cast<int>(src_width), static_cast<int>(src_height), src,
                                  &src_info, DIB_RGB_COLORS, SRCCOPY);
  if (lines == 0 || lines == GDI_ERROR) {
    return Status::IoError;
  }
  out->data = bits_;
  out->stride = out_width * 4u;
  out->size = static_cast<std::size_t>(out->stride) * static_cast<std::size_t>(out_height);
  out->capacity = out->size;
  out->width = static_cast<std::uint16_t>(out_width);
  out->height = static_cast<std::uint16_t>(out_height);
  out->format = PixelFmt::BGRA8;
  return Status::Ok;
}

}  // namespace media
}  // namespace nycdesk
