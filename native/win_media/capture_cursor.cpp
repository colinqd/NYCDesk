// 系统光标 → CursorShape 的读取（GDI / DXGI 两条不含指针的捕获路径共用）。
//
// 为什么读形状这件事必须在平台层、而合成不在：读形状全是 OS API（GetCursorInfo、
// GetIconInfo、GetDIBits），合成是纯像素运算且两条路径必须一模一样（见 cursor_bake.hpp）。
// 一条路径自己画、另一条用系统画，用户会在切级时看到指针形状/位置跳一下。
//
// 系统光标有两种来源，读取时必须分别翻译：
//   1. **32bpp 带 alpha**（Vista 起的所有系统光标）：颜色位图的 alpha 就是我们要的覆盖率，
//      原样交给合成层；alpha 全为 0 说明这不是带 alpha 的光标，退回第 2 种。
//   2. **1bpp AND/XOR 掩码**（老应用 CreateCursor 出来的、以及 32bpp 但没有 alpha 的）：
//      语义是 screen = (screen AND mask) XOR color，四种组合分别是
//      透明 / 黑 / 白 / 反色。反色是 I 型光标压在文字上的高亮描边，用 alpha 表达不出来，
//      所以合成层的 op 里专门留了一档 kInvert。
//
// 单色光标的坑：此时 GetIconInfo 给的 hbmMask 高度是**两倍**，上半是 AND、下半是 XOR
// （MSDN ICONINFO 原文 "the AND mask in the upper half and the XOR mask in the lower half"）。
// 按 height 读会只拿到 AND 掩码，XOR 全丢 —— 表现为白色描边的光标变成纯黑一坨。

#include "dib_bgra.hpp"
#include "win_internal.hpp"

#include <algorithm>
#include <vector>

namespace nycdesk {
namespace media {
namespace win {
namespace {

// 光标尺寸上限。系统光标最大 128（48 是 200% 缩放的常见值）；超过这个数的位图
// 说明 GetIconInfo 给的东西不是光标，或者尺寸字段被写坏了 —— 与其按它分配几十 MB，不如拒绝。
constexpr std::int32_t kMaxCursorEdge = 512;

// 32bpp 颜色位图里「这一点是不是白的」：1bpp 掩码经 GetDIBits 转成 32bpp 后只有
// 0x000000 与 0xFFFFFF 两种值。取三分量之或而不是只看 r，将来换成别的调色板也不会错。
bool IsWhite(const std::uint8_t* pixel) noexcept { return (pixel[0] | pixel[1] | pixel[2]) != 0; }

// GetIconInfo 返回的两个位图归**调用方**释放。用它做 RAII：漏一个就是每帧 2 个 GDI 对象，
// 30fps 跑一小时是 21 万个，GDI 对象上限 10000 时会整段捕获直接失败（而错误码只报 InvalidHandle）。
struct IconInfoHolder {
  ICONINFO info{};
  ~IconInfoHolder() {
    if (info.hbmColor != nullptr) {
      ::DeleteObject(info.hbmColor);
    }
    if (info.hbmMask != nullptr) {
      ::DeleteObject(info.hbmMask);
    }
  }
};

// 位图 → 32bpp top-down BGRA。负 biHeight 就是 top-down（实测 Win11 26200 + SDK 26100 生效），
// 与帧同向，省掉逐行翻转 —— 翻转写错一次就是上下颠倒的指针，而且只在非正方形光标上看得出。
bool ReadBitmapBgra32(HDC dc, HBITMAP bitmap, std::int32_t width, std::int32_t height,
                      std::vector<std::uint8_t>* out) {
  out->assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u, 0);
  BITMAPINFO info = TopDownBgraInfo(static_cast<std::uint32_t>(width),
                                         static_cast<std::uint32_t>(height));
  const int lines = ::GetDIBits(dc, bitmap, 0, static_cast<UINT>(height), out->data(), &info, DIB_RGB_COLORS);
  // GetDIBits 返回实际扫描行数：少于 height 说明位图比声明的小，按它去读越界。
  return lines == height;
}

}  // namespace

bool ReadSystemCursor(CursorState* out) noexcept {
  if (out == nullptr) {
    return false;
  }
  *out = CursorState{};

  CURSORINFO cursor_info{};
  cursor_info.cbSize = sizeof(CURSORINFO);
  if (::GetCursorInfo(&cursor_info) == FALSE) {
    return false;
  }
  // 只有 CURSOR_SHOWING 才是「用户现在真的看得到」。窗口把光标设成 nullptr 时这一位是 0，
  // 此时画面里画一个指针等于凭空造出一个用户没在用的指针（比如播放器隐藏指针的全屏状态）。
  if ((cursor_info.flags & CURSOR_SHOWING) == 0 || cursor_info.hCursor == nullptr) {
    return false;
  }
  if (!ReadCursorShapeFromIcon(cursor_info.hCursor, &out->shape)) {
    return false;
  }
  out->screen_x = cursor_info.ptScreenPos.x;
  out->screen_y = cursor_info.ptScreenPos.y;
  return true;
}

bool WinCursorSource::ReadCursor(CursorSample* out) {
  CursorState state;
  if (out == nullptr || !ReadSystemCursor(&state)) {
    // 指针未显示 / 读不到形状：**不填假样本**（假样本会把主控端的指针画到左上角）。
    return false;
  }
  *out = CursorSample{};
  out->visible = true;
  out->screen_x = state.screen_x;
  out->screen_y = state.screen_y;
  out->shape = std::move(state.shape);
  return true;
}

bool ReadCursorShapeFromIcon(HICON icon_handle, CursorShape* out) noexcept {
  if (icon_handle == nullptr || out == nullptr) {
    return false;
  }
  *out = CursorShape{};

  IconInfoHolder icon;
  if (::GetIconInfo(icon_handle, &icon.info) == FALSE) {
    return false;
  }

  BITMAP color_bitmap{};
  BITMAP mask_bitmap{};
  const bool has_color =
      icon.info.hbmColor != nullptr && ::GetObjectW(icon.info.hbmColor, sizeof(BITMAP), &color_bitmap) == sizeof(BITMAP);
  const bool has_mask =
      icon.info.hbmMask != nullptr && ::GetObjectW(icon.info.hbmMask, sizeof(BITMAP), &mask_bitmap) == sizeof(BITMAP);
  if (!has_color && !has_mask) {
    return false;
  }

  // 颜色位图存在时尺寸以它为准；否则单色光标的掩码是双高（AND + XOR）。
  const std::int32_t width = has_color ? color_bitmap.bmWidth : mask_bitmap.bmWidth;
  const std::int32_t height = has_color ? color_bitmap.bmHeight : mask_bitmap.bmHeight / 2;
  if (width <= 0 || height <= 0 || width > kMaxCursorEdge || height > kMaxCursorEdge) {
    return false;
  }

  // GetDIBits 需要一块 DC 来解释位图的颜色；用屏幕 DC（本层不持有它，用完立刻还）。
  HDC screen_dc = ::GetDC(nullptr);
  if (screen_dc == nullptr) {
    return false;
  }

  std::vector<std::uint8_t> color;
  bool has_alpha = false;
  if (has_color) {
    // 颜色位图读不出来时整帧不画：退回掩码路径需要一份可信的 XOR 位，而这里恰恰没读到。
    if (!ReadBitmapBgra32(screen_dc, icon.info.hbmColor, width, height, &color)) {
      ::ReleaseDC(nullptr, screen_dc);
      return false;
    }
    for (std::size_t index = 0; index < static_cast<std::size_t>(width) * static_cast<std::size_t>(height); ++index) {
      if (color[index * 4u + 3u] != 0) {
        has_alpha = true;
        break;
      }
    }
  }

  CursorShape& shape = *out;
  shape.width = width;
  shape.height = height;
  shape.hotspot_x = icon.info.xHotspot;
  shape.hotspot_y = icon.info.yHotspot;
  shape.color.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u, 0);
  shape.op.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);
  const std::size_t pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);

  if (has_alpha) {
    for (std::size_t index = 0; index < pixels; ++index) {
      const std::uint8_t* source = color.data() + index * 4u;
      const std::uint8_t alpha = source[3];
      const CursorPixelOp op = (alpha == 0) ? CursorPixelOp::kSkip
                                            : ((alpha == 255) ? CursorPixelOp::kOpaque : CursorPixelOp::kBlend);
      shape.op[index] = static_cast<std::uint8_t>(op);
      shape.color[index * 4u + 0u] = source[0];
      shape.color[index * 4u + 1u] = source[1];
      shape.color[index * 4u + 2u] = source[2];
      shape.color[index * 4u + 3u] = alpha;
    }
  } else {
    // 老式 AND/XOR：掩码必须在。读不全就整帧不画（宁可这一帧没有指针，也不要画错形状）。
    std::vector<std::uint8_t> mask;
    const std::int32_t mask_height = has_color ? height : height * 2;
    if (!has_mask || !ReadBitmapBgra32(screen_dc, icon.info.hbmMask, width, mask_height, &mask)) {
      ::ReleaseDC(nullptr, screen_dc);
      return false;
    }
    for (std::int32_t y = 0; y < height; ++y) {
      for (std::int32_t x = 0; x < width; ++x) {
        const std::size_t index = static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                                  static_cast<std::size_t>(x);
        const std::uint8_t* and_pixel = mask.data() + index * 4u;
        // 单色光标的 XOR 位在下半张掩码里；颜色位图存在时 XOR 位就在它的像素值里。
        const std::uint8_t* xor_pixel = has_color ? (color.data() + index * 4u)
                                                  : (mask.data() + (index * 4u) +
                                                     static_cast<std::size_t>(height) * static_cast<std::size_t>(width) * 4u);
        const bool and_white = IsWhite(and_pixel);
        const bool xor_white = IsWhite(xor_pixel);
        CursorPixelOp op = CursorPixelOp::kSkip;
        if (and_white) {
          // 掩码位=1 表示「保留屏幕」：颜色位为 1 则反色（I 型光标的高亮描边），否则完全透明。
          op = xor_white ? CursorPixelOp::kInvert : CursorPixelOp::kSkip;
        } else {
          // 掩码位=0 表示「屏幕清零后异或颜色」：黑色或白色不透明像素。
          op = CursorPixelOp::kOpaque;
        }
        shape.op[index] = static_cast<std::uint8_t>(op);
        const std::uint8_t value = xor_white ? 0xFF : 0x00;
        shape.color[index * 4u + 0u] = value;
        shape.color[index * 4u + 1u] = value;
        shape.color[index * 4u + 2u] = value;
        shape.color[index * 4u + 3u] = 0xFF;
      }
    }
  }

  ::ReleaseDC(nullptr, screen_dc);
  return shape.valid();
}

}  // namespace win
}  // namespace media
}  // namespace nycdesk
