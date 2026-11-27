// 光标烘焙：把系统指针合进一帧 BGRA8 画面（GDI / DXGI 两条不含指针的捕获路径共用）。
//
// 为什么这一层要存在：三条捕获路径里只有 WGC 能让系统把指针画进帧
// （IGraphicsCaptureSession2::IsCursorCaptureEnabled）。GDI 的 BitBlt 只给合成好的
// 桌面内容、DXGI 的 Desktop Duplication 更是明确规定「指针在另一套接口里」，
// 两者都拿不到指针。落到这两级的用户看到的是「能点、能滚，但画面上没有指针」——
// 而指针是唯一的视觉反馈，缺了它，点击落点就无从确认。
//
// 为什么放在 common 而不是平台层：这是**纯像素运算**（热点偏移 + 裁剪 + alpha 合成），
// 没有一行 OS API，与 bgra_to_nv12.cpp 同性质。平台层只负责把系统光标读成
// CursorShape（GetCursorInfo/GetIconInfo/GetDIBits 那几步），合成只此一份 ——
// 两份合成实现迟早对「半透明像素怎么算」有不同理解，而画面里那种差异肉眼可见。
//
// 为什么不用 DrawIconEx（系统帮我们画）：它要求一块 DC，而 DXGI 那条路径手里只有
// 一块 CPU 缓冲。为了用它就得每帧把整帧 memcpy 进 DIB 再由 GDI 画回来（1080p 一次 8MB），
// 或者把「读形状」与「合成」拆成两份实现。只向系统要数据、自己合成，两条路径共用一份代码。

#ifndef NYCDESK_MEDIA_CURSOR_BAKE_HPP_
#define NYCDESK_MEDIA_CURSOR_BAKE_HPP_

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nycdesk {
namespace media {

// 一个光标像素怎么落到画面上。
//
// 为什么是枚举而不是「有没有 alpha 的布尔」：系统光标有两种来源，
//   * 32bpp 带 alpha 的（Vista 起的所有系统光标）：只需要「跳过 / 直接覆盖 / 按 alpha 混合」；
//   * 老的 1bpp AND+XOR 掩码光标：语义是 screen = (screen AND mask) XOR color，
//     它同时需要「透明 / 黑 / 白 / **反色**」四态 —— 反色是 I 型光标在文字上的高亮描边，
//     用 alpha 混合表达不出来。
// 两种来源在读取时就被翻译成同一套 op，合成循环因此只有一份。
enum class CursorPixelOp : std::uint8_t {
  kSkip = 0,    // 不画（透明）
  kOpaque = 1,  // 直接覆盖成 color 的 (b,g,r)
  kBlend = 2,   // 按 color 的 a 与目标混合
  kInvert = 3,  // 目标像素反色（老式 XOR 光标的高亮描边）
};

// 光标形状的一次快照。color 是 BGRA8 紧凑排列（stride = width*4，top-down，与帧同向）。
// hotspot 是热点在这个位图里的像素偏移 —— 合成时「热点对准屏幕坐标」，不是左上角对准。
struct CursorShape {
  std::int32_t width{0};
  std::int32_t height{0};
  std::int32_t hotspot_x{0};
  std::int32_t hotspot_y{0};
  std::vector<std::uint8_t> color;  // width*height*4
  std::vector<std::uint8_t> op;     // width*height

  // 读取侧忘记填 color/op 时合成必须拒绝，而不是按越界尺寸去读 —— 那会是崩溃而不是模糊。
  bool valid() const noexcept {
    if (width <= 0 || height <= 0) {
      return false;
    }
    const std::size_t pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    return color.size() == pixels * 4u && op.size() == pixels;
  }
};

// 把光标合进 frame（就地修改）。坐标全部是**虚拟桌面**口径：
//   cursor_x/cursor_y      光标热点在虚拟桌面里的位置（副屏在主屏左侧时可为负）；
//   display_origin_x/y     这一帧对应的显示器左上角在虚拟桌面里的位置。
// 所以帧内位置 = cursor - display_origin - hotspot，再由这里裁剪到帧边界：
// 光标压到屏幕边缘时只画还在帧内的部分，完全在本屏外时一个像素都不写。
//
// frame_stride 是行字节数（≥ width*4）：GDI 的 DIB 与读回缓冲都可能带行尾 padding，
// 按 stride 走而不是按 width*4 走，否则宽高不是同一口径时画面会整片歪掉。
//
// 返回 true = 光标落点与本帧相交（这一帧里应该看得到指针）；false = 没画。
bool CompositeCursor(const CursorShape& shape, std::int32_t cursor_x, std::int32_t cursor_y,
                     std::int32_t display_origin_x, std::int32_t display_origin_y, std::uint8_t* frame,
                     std::int32_t frame_width, std::int32_t frame_height, std::uint32_t frame_stride) noexcept;

}  // namespace media
}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_CURSOR_BAKE_HPP_
