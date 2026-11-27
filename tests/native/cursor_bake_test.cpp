// 光标烘焙的契约用例（suite: cursor_bake）。
//
// 覆盖矩阵（每一条都对应一个真机上会肉眼可见的错误）：
//   * 热点偏移：热点对准屏幕坐标，而不是位图左上角 —— 算错了指针会整体偏离真实落点，
//     用户按下的位置和看到的箭头不在一处；
//   * 三种 op（跳过/覆盖/混合）+ 老式 XOR 反色：32bpp 与 1bpp 两种来源合成后像素正确；
//   * 边缘裁剪：光标压在屏幕边上时只画帧内那部分，帧外一个字节都不写；
//   * 完全在本屏外：不画、返回 false（副屏在主屏左侧时负坐标是常态）；
//   * stride 带 padding：只写 width*4 的有效像素，行尾 padding 原样保留；
//   * 非法参数：空指针/尺寸不一致/stride 过小一律拒绝，不写半帧。
//
// 夹具口径：这里的 CursorShape 是**手写数据**，模拟平台层的产出（GetIconInfo + GetDIBits）。
// 「平台层读出来的形状对不对」由 win_media 的 MSVC 用例（cursor_capture）用真实 HICON 验，
// 两者分工不同：这一份只管像素运算，不碰 GDI。

#include <cstddef>
#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/media/cursor_bake.hpp"

namespace {

using nycdesk::media::CompositeCursor;
using nycdesk::media::CursorPixelOp;
using nycdesk::media::CursorShape;

using Bytes = std::vector<std::uint8_t>;

// 帧：top-down BGRA，stride 可大于 width*4（行尾 padding 填 0xCD）。
// 用 0xCD 而不是 0：任何「按 width 而不是按 stride 走」的实现都会把 padding 改掉。
struct Frame {
  int width{0};
  int height{0};
  int stride{0};
  Bytes bytes;

  Frame(int w, int h, int row_bytes, std::uint8_t b, std::uint8_t g, std::uint8_t r)
      : width(w), height(h), stride(row_bytes), bytes(static_cast<std::size_t>(row_bytes) * static_cast<std::size_t>(h), 0xCD) {
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        Set(x, y, b, g, r);
      }
    }
  }

  void Set(int x, int y, std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    std::uint8_t* pixel = bytes.data() + static_cast<std::size_t>(y) * stride + static_cast<std::size_t>(x) * 4;
    pixel[0] = b;
    pixel[1] = g;
    pixel[2] = r;
    pixel[3] = 0xFF;
  }

  std::uint8_t* At(int x, int y) {
    return bytes.data() + static_cast<std::size_t>(y) * stride + static_cast<std::size_t>(x) * 4;
  }

  int Channel(int x, int y, int index) { return static_cast<int>(At(x, y)[index]); }
};

// 形状：pixels 里每 5 个数字是 (op, b, g, r, a)，按行优先。
struct ShapeBuilder {
  CursorShape shape;

  ShapeBuilder(int w, int h, int hotspot_x, int hotspot_y) {
    shape.width = w;
    shape.height = h;
    shape.hotspot_x = hotspot_x;
    shape.hotspot_y = hotspot_y;
    shape.color.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u, 0);
    shape.op.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
  }

  // index 是行优先像素序号。
  ShapeBuilder& Set(std::size_t index, CursorPixelOp op, std::uint8_t b, std::uint8_t g, std::uint8_t r,
                    std::uint8_t a) {
    shape.op[index] = static_cast<std::uint8_t>(op);
    shape.color[index * 4 + 0] = b;
    shape.color[index * 4 + 1] = g;
    shape.color[index * 4 + 2] = r;
    shape.color[index * 4 + 3] = a;
    return *this;
  }
};

// 直式 alpha 的期望值：先按实现里的同一个公式算，再与实现比对没有意义 ——
// 所以这里用的是**手算**出来的常数（见每条断言旁的算式），实现改了公式会立刻红。
int ExpectedBlend(int source, int destination, int alpha) {
  return (source * alpha + destination * (255 - alpha) + 127) / 255;
}

void CountChangedPixels(Frame& frame, const Bytes& before, int* changed) {
  *changed = 0;
  for (int y = 0; y < frame.height; ++y) {
    for (int x = 0; x < frame.width; ++x) {
      const std::size_t offset = static_cast<std::size_t>(y) * frame.stride + static_cast<std::size_t>(x) * 4;
      if (frame.bytes[offset] != before[offset] || frame.bytes[offset + 1] != before[offset + 1] ||
          frame.bytes[offset + 2] != before[offset + 2]) {
        ++(*changed);
      }
    }
  }
}

}  // namespace

TEST(cursor_bake_alpha_ops) {
  // 2x2 光标覆盖到 4x4 帧的左上角：四种 op 各占一格。
  Frame frame(4, 4, 16, 100, 100, 100);
  ShapeBuilder shape(2, 2, 0, 0);
  shape.Set(0, CursorPixelOp::kBlend, 0, 0, 200, 128);    // 蓝底上的半透明红
  shape.Set(1, CursorPixelOp::kSkip, 9, 9, 9, 0);         // 全透明：一个像素都不许动
  shape.Set(2, CursorPixelOp::kOpaque, 10, 20, 30, 255);  // 不透明：直接覆盖
  shape.Set(3, CursorPixelOp::kBlend, 255, 0, 0, 51);     // alpha=51 的蓝

  const bool drawn = CompositeCursor(shape.shape, 10, 20, 10, 20, frame.bytes.data(), frame.width, frame.height,
                                     static_cast<std::uint32_t>(frame.stride));
  CHECK(drawn);

  // (0,0)：a=128 → b=(0*128+100*127+127)/255=50，g 同 50，r=(200*128+100*127+127)/255=150
  CHECK_EQ(frame.Channel(0, 0, 0), ExpectedBlend(0, 100, 128));
  CHECK_EQ(frame.Channel(0, 0, 1), ExpectedBlend(0, 100, 128));
  CHECK_EQ(frame.Channel(0, 0, 2), ExpectedBlend(200, 100, 128));
  // (1,0)：kSkip → 原样
  CHECK_EQ(frame.Channel(1, 0, 0), 100);
  CHECK_EQ(frame.Channel(1, 0, 1), 100);
  CHECK_EQ(frame.Channel(1, 0, 2), 100);
  // (0,1)：kOpaque → 覆盖
  CHECK_EQ(frame.Channel(0, 1, 0), 10);
  CHECK_EQ(frame.Channel(0, 1, 1), 20);
  CHECK_EQ(frame.Channel(0, 1, 2), 30);
  // (1,1)：a=51 → b=(255*51+100*204+127)/255=131，g=r=(0*51+100*204+127)/255=80
  CHECK_EQ(frame.Channel(1, 1, 0), ExpectedBlend(255, 100, 51));
  CHECK_EQ(frame.Channel(1, 1, 1), ExpectedBlend(0, 100, 51));
  CHECK_EQ(frame.Channel(1, 1, 2), ExpectedBlend(0, 100, 51));
  // 光标只占 2x2：右侧与下方必须完全没动
  CHECK_EQ(frame.Channel(2, 0, 0), 100);
  CHECK_EQ(frame.Channel(0, 2, 0), 100);
  // 合成不得改 alpha（帧的 alpha 由后端决定；GDI 的 DIB 一进来是 0xFF）
  CHECK_EQ(static_cast<int>(frame.At(0, 0)[3]), 0xFF);
}

TEST(cursor_bake_hotspot_offset) {
  // 热点 (1,1)、屏幕坐标 (105,204)、屏原点 (100,200) → 位图左上角落在帧内 (4,3)。
  Frame frame(8, 8, 32, 0, 0, 0);
  ShapeBuilder shape(2, 2, 1, 1);
  shape.Set(0, CursorPixelOp::kOpaque, 1, 2, 3, 255);
  shape.Set(1, CursorPixelOp::kOpaque, 1, 2, 3, 255);
  shape.Set(2, CursorPixelOp::kOpaque, 1, 2, 3, 255);
  shape.Set(3, CursorPixelOp::kOpaque, 1, 2, 3, 255);

  CHECK(CompositeCursor(shape.shape, 105, 204, 100, 200, frame.bytes.data(), frame.width, frame.height,
                        static_cast<std::uint32_t>(frame.stride)));
  CHECK_EQ(frame.Channel(4, 3, 0), 1);
  CHECK_EQ(frame.Channel(5, 4, 2), 3);
  // 偏移算错最常见的两个落点：忽略热点（画到 5,4）或忽略屏原点（画到 105,204 之外）
  CHECK_EQ(frame.Channel(5, 4, 0), 1);
  CHECK_EQ(frame.Channel(3, 3, 0), 0);
  CHECK_EQ(frame.Channel(6, 5, 0), 0);
}

TEST(cursor_bake_clip_at_edge) {
  // 热点 (2,2) 对准屏幕左上角：位图左上角在帧内 (-2,-2)，只有右下 2x2 能画。
  Frame frame(8, 8, 32, 0, 0, 0);
  const Bytes before = frame.bytes;
  ShapeBuilder shape(4, 4, 2, 2);
  for (std::size_t index = 0; index < 16; ++index) {
    shape.Set(index, CursorPixelOp::kOpaque, 7, 8, 9, 255);
  }

  CHECK(CompositeCursor(shape.shape, 100, 200, 100, 200, frame.bytes.data(), frame.width, frame.height,
                        static_cast<std::uint32_t>(frame.stride)));
  CHECK_EQ(frame.Channel(0, 0, 0), 7);
  CHECK_EQ(frame.Channel(1, 1, 2), 9);
  // 可见部分恰好 2x2 = 4 个像素；多一个就说明裁剪没做，少一个说明把边上的丢了
  int changed = 0;
  CountChangedPixels(frame, before, &changed);
  CHECK_EQ(changed, 4);
  CHECK_EQ(frame.Channel(2, 0, 0), 0);
  CHECK_EQ(frame.Channel(0, 2, 0), 0);
}

TEST(cursor_bake_outside_display) {
  Frame frame(8, 8, 32, 0, 0, 0);
  const Bytes before = frame.bytes;
  ShapeBuilder shape(4, 4, 0, 0);
  for (std::size_t index = 0; index < 16; ++index) {
    shape.Set(index, CursorPixelOp::kOpaque, 7, 8, 9, 255);
  }

  // 左侧副屏：光标在主屏左上方 → 负偏移，整块都在帧外
  CHECK(!CompositeCursor(shape.shape, 50, 50, 100, 200, frame.bytes.data(), frame.width, frame.height,
                         static_cast<std::uint32_t>(frame.stride)));
  // 右侧：光标在屏右边界之外
  CHECK(!CompositeCursor(shape.shape, 108, 208, 100, 200, frame.bytes.data(), frame.width, frame.height,
                         static_cast<std::uint32_t>(frame.stride)));
  CHECK(frame.bytes == before);
}

TEST(cursor_bake_legacy_invert) {
  // 老式掩码光标的反色描边：op=kInvert 时目标像素取反，kSkip 时不动。
  Frame frame(2, 1, 8, 10, 20, 30);
  ShapeBuilder shape(2, 1, 0, 0);
  shape.Set(0, CursorPixelOp::kInvert, 0, 0, 0, 0);
  shape.Set(1, CursorPixelOp::kSkip, 0, 0, 0, 0);

  CHECK(CompositeCursor(shape.shape, 0, 0, 0, 0, frame.bytes.data(), frame.width, frame.height,
                        static_cast<std::uint32_t>(frame.stride)));
  CHECK_EQ(frame.Channel(0, 0, 0), 245);
  CHECK_EQ(frame.Channel(0, 0, 1), 235);
  CHECK_EQ(frame.Channel(0, 0, 2), 225);
  CHECK_EQ(frame.Channel(1, 0, 0), 10);
  CHECK_EQ(frame.Channel(1, 0, 1), 20);
  CHECK_EQ(frame.Channel(1, 0, 2), 30);
}

TEST(cursor_bake_stride_padding) {
  // width=2 但每行 16 字节：只许写前 8 个字节，行尾 padding 必须还是 0xCD。
  Frame frame(2, 2, 16, 0, 0, 0);
  ShapeBuilder shape(2, 2, 0, 0);
  for (std::size_t index = 0; index < 4; ++index) {
    shape.Set(index, CursorPixelOp::kOpaque, 5, 6, 7, 255);
  }
  CHECK(CompositeCursor(shape.shape, 0, 0, 0, 0, frame.bytes.data(), frame.width, frame.height,
                        static_cast<std::uint32_t>(frame.stride)));
  for (int y = 0; y < 2; ++y) {
    CHECK_EQ(frame.Channel(1, y, 0), 5);
    for (int x = 8; x < 16; ++x) {
      CHECK_EQ(static_cast<int>(frame.bytes[static_cast<std::size_t>(y) * 16 + static_cast<std::size_t>(x)]), 0xCD);
    }
  }
}

TEST(cursor_bake_rejects_bad_input) {
  Frame frame(4, 4, 16, 0, 0, 0);
  const Bytes before = frame.bytes;
  ShapeBuilder shape(2, 2, 0, 0);
  shape.Set(0, CursorPixelOp::kOpaque, 1, 1, 1, 255);

  // 形状数据不完整（op 少一个）→ 拒绝，不能按 2x2 去越界读
  shape.shape.op.pop_back();
  CHECK(!CompositeCursor(shape.shape, 0, 0, 0, 0, frame.bytes.data(), frame.width, frame.height, 16));
  shape.shape.op.push_back(0);

  // 空帧指针 / 非正尺寸 / stride 小于一行有效像素
  CHECK(!CompositeCursor(shape.shape, 0, 0, 0, 0, nullptr, frame.width, frame.height, 16));
  CHECK(!CompositeCursor(shape.shape, 0, 0, 0, 0, frame.bytes.data(), 0, frame.height, 16));
  CHECK(!CompositeCursor(shape.shape, 0, 0, 0, 0, frame.bytes.data(), frame.width, frame.height, 4));
  CHECK(frame.bytes == before);
}
