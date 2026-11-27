// GDI / DXGI 路径的系统光标读取（MSVC ctest 用例，suite: cursor_capture）。
//
// 为什么必须单独有这份用例：cursor_bake（MinGW 侧）验的是「给了形状之后像素算得对不对」，
// 而**形状本身怎么从 Windows 读出来**只能在这里验 —— 它全是 OS API
// （GetIconInfo / GetDIBits / CreateIconIndirect）：
//   * 32bpp 带 alpha 的光标：alpha 必须原样进入合成，半透明边缘才能抗锯齿；
//   * 32bpp 但 alpha 全为 0 的（老应用 CreateIcon 出来的）：必须**退回** AND/XOR 掩码路径，
//     否则整块形状被判成透明 —— 画面里没有指针，而 cursor_baked 还报 1；
//   * 1bpp 单色光标（CreateCursor）：掩码是**双高**（上半 AND、下半 XOR），
//     按 height 读会只拿到 AND，白色描边全丢，表现为指针变成纯黑一坨；
//   * 反色位：screen = (screen AND mask) XOR color 的 mask=1/color=1 必须翻成 kInvert。
//
// 系统当前光标是什么由用户的手决定，所以这里一律用 CreateIconIndirect / CreateCursor
// 造合成光标，再不经过 GetCursorInfo 直接调 ReadCursorShapeFromIcon —— 用例不依赖桌面状态。

#include "win_internal.hpp"

#include <cstdio>
#include <vector>

namespace {

using nycdesk::media::CompositeCursor;
using nycdesk::media::CursorPixelOp;
using nycdesk::media::CursorShape;
using nycdesk::media::win::ReadCursorShapeFromIcon;

int g_failures = 0;

void Check(bool condition, const char* what, int line) {
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL line %d: %s\n", line, what);
  }
}

#define EXPECT(cond) Check((cond), #cond, __LINE__)

CursorPixelOp OpAt(const CursorShape& shape, int x, int y) {
  return static_cast<CursorPixelOp>(
      shape.op[static_cast<std::size_t>(y) * static_cast<std::size_t>(shape.width) + static_cast<std::size_t>(x)]);
}

// 32bpp color 位图 + 1bpp 掩码 → 图标。alpha 由调用方按 pixels 填。
struct ColorIcon {
  HBITMAP color{nullptr};
  HBITMAP mask{nullptr};
  HICON icon{nullptr};
  void* bits{nullptr};

  bool Create(int width, int height, const std::vector<unsigned char>& bgra, int hotspot_x, int hotspot_y) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    color = ::CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (color == nullptr || bits == nullptr) {
      return false;
    }
    for (std::size_t index = 0; index < bgra.size(); ++index) {
      static_cast<unsigned char*>(bits)[index] = bgra[index];
    }
    // 掩码全 0（= 整块 AND 允许绘制）：显式测「alpha 路径优先于掩码」。
    mask = ::CreateBitmap(width, height, 1, 1, nullptr);
    if (mask == nullptr) {
      return false;
    }
    ICONINFO info_struct{};
    info_struct.fIcon = FALSE;  // 光标，不是图标
    info_struct.xHotspot = static_cast<DWORD>(hotspot_x);
    info_struct.yHotspot = static_cast<DWORD>(hotspot_y);
    info_struct.hbmColor = color;
    info_struct.hbmMask = mask;
    icon = ::CreateIconIndirect(&info_struct);
    return icon != nullptr;
  }

  ~ColorIcon() {
    if (icon != nullptr) {
      ::DestroyIcon(icon);
    }
    if (color != nullptr) {
      ::DeleteObject(color);
    }
    if (mask != nullptr) {
      ::DeleteObject(mask);
    }
  }
};

}  // namespace

int main() {
  // 1) 32bpp 带 alpha：三种 alpha（0 / 128 / 255）分别翻成 kSkip / kBlend / kOpaque。
  {
    const int width = 2;
    const int height = 2;
    // 行优先 BGRA：alpha 0x00 / 0x80 / 0xFF / 0xFF
    const std::vector<unsigned char> bgra = {
        10, 20, 30, 0x00,   // (0,0) 全透明
        40, 50, 60, 0x80,   // (1,0) 半透明
        70, 80, 90, 0xFF,   // (0,1) 不透明
        100, 110, 120, 0xFF // (1,1) 不透明
    };
    ColorIcon fixture;
    EXPECT(fixture.Create(width, height, bgra, 1, 0));
    CursorShape shape;
    EXPECT(ReadCursorShapeFromIcon(fixture.icon, &shape));
    EXPECT(shape.width == width);
    EXPECT(shape.height == height);
    EXPECT(shape.hotspot_x == 1);
    EXPECT(shape.hotspot_y == 0);
    if (shape.valid()) {
      EXPECT(OpAt(shape, 0, 0) == CursorPixelOp::kSkip);
      EXPECT(OpAt(shape, 1, 0) == CursorPixelOp::kBlend);
      EXPECT(OpAt(shape, 0, 1) == CursorPixelOp::kOpaque);
      EXPECT(OpAt(shape, 1, 1) == CursorPixelOp::kOpaque);
      // 颜色必须逐通道原样过来（B/G/R 是直式非预乘：alpha=0x80 时颜色不得被乘暗）
      // (x=1,y=0) → 像素序号 1：颜色必须逐通道原样过来（直式非预乘：alpha=0x80 时 B 仍是 40）
      EXPECT(shape.color[(0 * width + 1) * 4 + 0] == 40);
      EXPECT(shape.color[(0 * width + 1) * 4 + 3] == 0x80);
    }
  }

  // 2) 32bpp 但 alpha 全 0：必须退回 AND/XOR 掩码路径，而不是整块判成透明。
  {
    const int width = 2;
    const int height = 1;
    // 掩码全 0 = 「屏幕清零后异或颜色」，颜色位为黑 → 两个不透明黑像素
    const std::vector<unsigned char> bgra = {0, 0, 0, 0, 0, 0, 0, 0};
    ColorIcon fixture;
    EXPECT(fixture.Create(width, height, bgra, 0, 0));
    CursorShape shape;
    EXPECT(ReadCursorShapeFromIcon(fixture.icon, &shape));
    if (shape.valid()) {
      EXPECT(OpAt(shape, 0, 0) == CursorPixelOp::kOpaque);
      EXPECT(OpAt(shape, 1, 0) == CursorPixelOp::kOpaque);
      EXPECT(shape.color[0] == 0x00);
    }
  }

  // 3) 1bpp 单色光标：AND/XOR 双高掩码的四种组合。
  //    CreateCursor 的 AND/XOR 平面按行从上到下、每行 16 位对齐。
  {
    const int width = 8;
    const int height = 2;
    // AND 平面（第 0 行 0b10100000, 第 1 行 0b01000000）
    BYTE and_plane[2 * 2] = {0xA0, 0x00, 0x40, 0x00};
    // XOR 平面（第 0 行 0b00000000 → 黑；第 1 行 0b10000000）
    BYTE xor_plane[2 * 2] = {0x00, 0x00, 0x80, 0x00};
    HICON mono = ::CreateCursor(::GetModuleHandleW(nullptr), 1, 1, width, height, and_plane, xor_plane);
    EXPECT(mono != nullptr);
    if (mono != nullptr) {
      CursorShape shape;
      EXPECT(ReadCursorShapeFromIcon(mono, &shape));
      EXPECT(shape.width == width);
      EXPECT(shape.height == height);
      EXPECT(shape.hotspot_x == 1);
      if (shape.valid()) {
        // 第 0 行：AND=1 XOR=0 → 透明（掩码位=1 表示保留屏幕）
        EXPECT(OpAt(shape, 0, 0) == CursorPixelOp::kSkip);
        // 第 0 行第 2 个像素：AND=1 XOR=0 → 透明
        EXPECT(OpAt(shape, 2, 0) == CursorPixelOp::kSkip);
        // 第 0 行第 1 个像素：AND=0 XOR=0 → 不透明黑
        EXPECT(OpAt(shape, 1, 0) == CursorPixelOp::kOpaque);
        EXPECT(shape.color[(0 * width + 1) * 4] == 0x00);
        // 第 1 行：AND=1 XOR=0 → 透明；AND=0 XOR=1 → 不透明白
        EXPECT(OpAt(shape, 1, 1) == CursorPixelOp::kSkip);
        EXPECT(OpAt(shape, 0, 1) == CursorPixelOp::kOpaque);
        EXPECT(shape.color[(1 * width + 0) * 4] == 0xFF);
      }
      ::DestroyCursor(mono);
    }
  }

  // 4) 反色位：AND=1 且 XOR=1 → kInvert（I 型光标压在文字上的高亮描边）。
  {
    const int width = 8;
    const int height = 1;
    BYTE and_plane[2] = {0x80, 0x00};  // 第 0 个像素 AND=1
    BYTE xor_plane[2] = {0x80, 0x00};  // 第 0 个像素 XOR=1
    HICON mono = ::CreateCursor(::GetModuleHandleW(nullptr), 0, 0, width, height, and_plane, xor_plane);
    EXPECT(mono != nullptr);
    if (mono != nullptr) {
      CursorShape shape;
      EXPECT(ReadCursorShapeFromIcon(mono, &shape));
      if (shape.valid()) {
        EXPECT(OpAt(shape, 0, 0) == CursorPixelOp::kInvert);
        EXPECT(OpAt(shape, 1, 0) == CursorPixelOp::kOpaque);
      }
      ::DestroyCursor(mono);
    }
  }

  // 5) 读到形状之后合成到位图：热点 (1,1) 对准屏幕 (201,301)、屏原点 (200,300) → 位图左上角在帧 (0,0)。
  {
    const int width = 2;
    const int height = 2;
    const std::vector<unsigned char> bgra = {
        0, 0, 255, 0xFF, 0, 0, 255, 0xFF, 0, 0, 255, 0xFF, 0, 0, 255, 0xFF};
    ColorIcon fixture;
    EXPECT(fixture.Create(width, height, bgra, 1, 1));
    CursorShape shape;
    EXPECT(ReadCursorShapeFromIcon(fixture.icon, &shape));

    const int frame_width = 4;
    const int frame_height = 4;
    std::vector<std::uint8_t> frame(static_cast<std::size_t>(frame_width) * 4u * frame_height, 0);
    for (std::size_t index = 0; index < frame.size(); index += 4) {
      frame[index + 3] = 0xFF;
    }
    EXPECT(CompositeCursor(shape, 201, 301, 200, 300, frame.data(), frame_width, frame_height, frame_width * 4u));
    // (0,0) 起 2x2 全是红（B=0,G=0,R=255）
    EXPECT(frame[(0 * frame_width + 0) * 4 + 2] == 255);
    EXPECT(frame[(1 * frame_width + 1) * 4 + 2] == 255);
    // 光标只占 2x2：帧内其余像素仍是黑
    EXPECT(frame[(2 * frame_width + 2) * 4 + 2] == 0);
  }

  // 6) 空句柄必须拒绝（而不是 GetIconInfo 失败后留下半截状态）。
  {
    CursorShape shape;
    EXPECT(!ReadCursorShapeFromIcon(nullptr, &shape));
    EXPECT(!shape.valid());
  }

  if (g_failures == 0) {
    std::printf("cursor_capture: 全部断言通过\n");
    return 0;
  }
  std::printf("cursor_capture: %d 处断言失败\n", g_failures);
  return 1;
}
