// GDI 后端（CaptureLevel::GdiDesktop，最后的兜底）。
//
// 为什么兜底要留着：WGC 被策略禁用、DXGI 复制会话被占满（最多 4 个）、驱动不支持时，
// 只有 BitBlt 几乎一定能把屏幕读出来。代价是全量重画 + 不含光标 + 不能抓受保护内容。
//
// 三条 GDI 特有的坑：
//   1. 必须用 32bpp DIB section（BI_RGB）并且 biHeight 取**负数**（top-down）。
//      正数会让 DIB 是 bottom-up，行序翻转，画面上下颠倒且 stride 方向相反；
//   2. 进程未声明 DPI 感知时 BitBlt 抓的是缩放后的逻辑桌面（4K+150% 只抓到 2560 宽），
//      所以 Init 里先 EnsureDpiAwareness；
//   3. 屏幕 DC 覆盖的是**整个虚拟桌面**（含负坐标），源坐标必须用显示器的虚拟桌面原点，
//      不能直接用 (0,0) —— 否则副屏在主屏左侧时抓的是主屏内容。
//
// 与 WGC 的语义差异：每次 BitBlt 都产生一帧（没有「内容变化才出帧」的概念）——
// 上层不能靠 GDI 的帧率判断画面是否在变化。
//
// 光标：BitBlt 抓不到指针（指针不在屏幕 DC 里，它由显示驱动/组合器叠加），
// 所以本层每帧自己把系统光标合进 DIB（见 capture_cursor.cpp + cursor_bake.hpp）。
// 不做这一步的后果是用户报的那条：「能点、能滚，但画面上看不到指针」——
// 而指针是唯一的视觉反馈，没有它就无从确认点击落点。
// 代价是每帧多两次 GetCursorInfo/GetIconInfo + 一块 ≤32x32 的位图读回，与一次全屏 BitBlt 相比可忽略。

#include "dib_bgra.hpp"
#include "win_internal.hpp"

#include <algorithm>
#include <vector>

namespace nycdesk {
namespace media {
namespace win {

GdiCapture::GdiCapture() noexcept = default;

GdiCapture::~GdiCapture() { Shutdown(); }

CaptureLevel GdiCapture::level() const noexcept { return CaptureLevel::GdiDesktop; }

Status GdiCapture::Init(const CaptureRequest& request) {
  Shutdown();
  MonitorRecord target;
  const Status target_status = BeginCaptureInit(request, &target);
  if (!IsOk(target_status)) {
    return target_status;
  }
  display_id_ = target.info.id;
  origin_x_ = target.rect.left;
  origin_y_ = target.rect.top;

  source_width_ = target.info.width;
  source_height_ = target.info.height;
  region_ = SourceRegion{};
  const Status status = RecreateSurface(target.info.width, target.info.height);
  if (!IsOk(status)) {
    Shutdown();
    return status;
  }
  // 本路径**有能力**把光标画进帧，所以如实报 true —— 契约里这一位问的是
  // 「这个后端会不会把光标画进帧」，不是「上一帧里恰好有没有指针」
  // （用户把鼠标移到副屏时帧里本来就没有指针，那不该让主控端突然多画一个本地光标）。
  cursor_baked_ = request.allow_cursor;
  ReportCaptureReady("gdi", cursor_baked_);
  return Status::Ok;
}

Status GdiCapture::RecreateSurface(std::uint32_t width, std::uint32_t height) {
  if (width == 0 || height == 0) {
    return Status::InvalidArgument;
  }
  if (width > 0x7FFF || height > 0x7FFF) {
    // DIB 的宽高是 LONG，超过 32767 的虚拟屏（拼接墙）不在本层支持范围内，
    // 与其截断出一个错位画面，不如显式拒绝。
    return Status::NotSupported;
  }

  if (bits_ != nullptr && width_ == width && height_ == height) {
    return Status::Ok;  // 尺寸没变，复用已有表面
  }

  if (screen_dc_ == nullptr) {
    screen_dc_ = ::GetDC(nullptr);
    if (screen_dc_ == nullptr) {
      return Status::Internal;
    }
  }

  if (memory_dc_ == nullptr) {
    memory_dc_ = ::CreateCompatibleDC(screen_dc_);
    if (memory_dc_ == nullptr) {
      return Status::Internal;
    }
  }

  if (bitmap_ != nullptr) {
    if (previous_object_ != nullptr) {
      ::SelectObject(memory_dc_, previous_object_);
      previous_object_ = nullptr;
    }
    ::DeleteObject(bitmap_);
    bitmap_ = nullptr;
    bits_ = nullptr;
  }

  // 负数 = top-down：行 0 就是屏幕最上面一行，直接和 FrameBuffer 的行主序对齐。
  BITMAPINFO info = TopDownBgraInfo(width, height);

  void* bits = nullptr;
  HBITMAP bitmap = ::CreateDIBSection(screen_dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (bitmap == nullptr || bits == nullptr) {
    return Status::Internal;
  }

  previous_object_ = ::SelectObject(memory_dc_, bitmap);
  bitmap_ = bitmap;
  bits_ = bits;
  width_ = width;
  height_ = height;
  return Status::Ok;
}

Status GdiCapture::SetCursorBaking(bool enabled) {
  // 与 DXGI 同一条：BitBlt 的结果里本来就没有指针，合成在本层，开关即时生效。
  cursor_baked_ = enabled;
  return Status::Ok;
}

Status GdiCapture::SetFrameGeometry(const FrameGeometry& geometry) {
  // GDI 只有一条便宜的杠杆：**少读几个像素**（BitBlt 只取 region）。它不做缩放 ——
  // 「BitBlt 完再 StretchDIBits」等于把 CPU 缩放搬进捕获层：耗时一分不省，却把缩放的成本
  // 藏进了抓屏计时里，报告里就再也分不清「抓屏慢」和「缩放慢」（NYCD-113 花了整轮才拆开）。
  // 所以目标尺寸与 region 尺寸不同时一律 NotSupported，由上层继续走 FrameScaler。
  if (geometry.out_width != 0 && geometry.out_height != 0) {
    const bool same_as_region =
        geometry.out_width == geometry.region.width && geometry.out_height == geometry.region.height;
    if (!same_as_region) {
      return Status::NotSupported;
    }
  }
  if (geometry.region.width == 0 || geometry.region.height == 0) {
    region_ = SourceRegion{};  // 整屏：恢复改前行为
    return Status::Ok;
  }
  if (source_width_ == 0 || source_height_ == 0) {
    return Status::NotSupported;  // 还没 Init：没有合法边界可比
  }
  if (geometry.region.x >= source_width_ || geometry.region.y >= source_height_ ||
      geometry.region.width > source_width_ - geometry.region.x ||
      geometry.region.height > source_height_ - geometry.region.y) {
    // 越界不裁到屏内：调用方按 region 算 ack 与尺寸，少一列会让 1:1 比对整体错位。
    return Status::InvalidArgument;
  }
  region_ = geometry.region;
  return Status::Ok;
}

Status GdiCapture::Acquire(FrameBuffer* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (memory_dc_ == nullptr || bits_ == nullptr || bitmap_ == nullptr) {
    return Status::NotFound;
  }
  // 表面尺寸跟着 region 走：BitBlt 的目标 DIB 只有 region 那么大，读回的字节数才真的少了。
  // 只在 region 变化时重建（一次 DIB 创建，不是每帧）。
  const std::uint32_t surface_width = (region_.width != 0) ? region_.width : source_width_;
  const std::uint32_t surface_height = (region_.height != 0) ? region_.height : source_height_;
  const Status reshaped = RecreateSurface(surface_width, surface_height);
  if (!IsOk(reshaped)) {
    return reshaped;
  }

  // 时间线：GDI 没有「等帧」这一步（BitBlt 自己去合成表面上取），所以整段耗时记在 copy 上。
  // 两级的 copy 数字放在一起看才有意义：WGC 的 copy 是跨适配器读回，GDI 的是 BitBlt。
  const std::uint64_t started_us = NowMicros();
  // CAPTUREBLT：把分层窗口（部分游戏/叠加层）也画进来；少了它会漏抓这些内容。
  const BOOL copied = ::BitBlt(memory_dc_, 0, 0, static_cast<int>(width_), static_cast<int>(height_), screen_dc_,
                               origin_x_ + static_cast<int>(region_.x),
                               origin_y_ + static_cast<int>(region_.y), SRCCOPY | CAPTUREBLT);
  if (copied == FALSE) {
    // BitBlt 失败只给 GetLastError（Win32 错误码，不是 HRESULT，不能拿 StatusFromHr 翻）。
    // 常见原因：目标 DIB 被 GDI 回收、源坐标超出虚拟桌面、会话正被锁屏切换。
    return Status::IoError;
  }

  // 指针必须画在 BitBlt **之后**：BitBlt 用 SRCCOPY 覆盖整个表面，先画就会被抹掉。
  if (cursor_baked_) {
    CursorState cursor;
    if (ReadSystemCursor(&cursor)) {
      media::CompositeCursor(cursor.shape, cursor.screen_x, cursor.screen_y,
                             origin_x_ + static_cast<std::int32_t>(region_.x),
                             origin_y_ + static_cast<std::int32_t>(region_.y),
                             static_cast<std::uint8_t*>(bits_), static_cast<std::int32_t>(width_),
                             static_cast<std::int32_t>(height_), width_ * 4u);
    }
  }

  const std::uint64_t now = NowMicros();
  TraceCaptureFrame("gdi", "frame", 0, now - started_us);
  out->data = static_cast<std::uint8_t*>(bits_);
  out->capacity = static_cast<std::size_t>(width_) * 4u * height_;
  out->size = out->capacity;
  out->width = static_cast<std::uint16_t>(std::min<std::uint32_t>(width_, 0xFFFFu));
  out->height = static_cast<std::uint16_t>(std::min<std::uint32_t>(height_, 0xFFFFu));
  out->stride = width_ * 4u;
  out->format = PixelFmt::BGRA8;
  out->display_id = display_id_;
  out->timestamp_us = now;
  out->cursor_baked = cursor_baked_;
  return Status::Ok;
}

void GdiCapture::Release(FrameBuffer* frame) {
  // DIB 的像素内存归 GDI 所有，Release 只清「有效字节数」，不动指针。
  if (frame != nullptr) {
    frame->size = 0;
  }
}

std::vector<DisplayInfo> GdiCapture::EnumerateDisplays() const { return ToDisplayInfos(EnumerateMonitors()); }

void GdiCapture::Shutdown() {
  if (memory_dc_ != nullptr) {
    if (previous_object_ != nullptr) {
      ::SelectObject(memory_dc_, previous_object_);
      previous_object_ = nullptr;
    }
    ::DeleteDC(memory_dc_);
    memory_dc_ = nullptr;
  }
  if (bitmap_ != nullptr) {
    ::DeleteObject(bitmap_);
    bitmap_ = nullptr;
  }
  if (screen_dc_ != nullptr) {
    ::ReleaseDC(nullptr, screen_dc_);
    screen_dc_ = nullptr;
  }
  bits_ = nullptr;
  width_ = 0;
  height_ = 0;
  source_width_ = 0;
  source_height_ = 0;
  region_ = SourceRegion{};
  origin_x_ = 0;
  origin_y_ = 0;
  cursor_baked_ = false;
}

}  // namespace win
}  // namespace media
}  // namespace nycdesk
