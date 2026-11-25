// W2.1：Windows 渲染器 ctest 用例。
//
// 为什么这组断言必须存在：
//   * 「共享纹理句柄非 0」证明 Init 真建出了可跨进程共享的纹理，而不是把帧存在
//     CPU 缓冲里假装呈现了 —— Flutter Texture 侧拿不到句柄就等于没有画面；
//   * NV12 60 帧 SSIM ≥ 0.998 覆盖解码器真实输出格式（decoder_mf.cpp:516 统一 NV12），
//     且参考 Y 与解码 Y 都由 common 的同一份 BgraToNv12 产出，测试不复制颜色公式；
//   * Resize 后仍可 Present 覆盖窗口缩放路径（缩放是用户最先触发的操作）。
//
// 回读只在本测试使用（ReadRendererBgraForTest），产品 Present 不做回读。

#include "win_internal.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

#include "nycdesk/media/color_convert.hpp"
#include "nycdesk/media/quality.hpp"
#include "nycdesk/media/viewer.hpp"

namespace {

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::StatusName;
using nycdesk::ByteSpan;
using nycdesk::PixelFmt;
using nycdesk::media::BgraToNv12;
using nycdesk::media::AccumulateYPlane;
using nycdesk::media::ComputeNv12Layout;
using nycdesk::media::CreateVideoRenderer;
using nycdesk::media::FrameBuffer;
using nycdesk::media::Nv12Layout;
using nycdesk::media::NonBlackRatioY;
using nycdesk::media::RenderTarget;
using nycdesk::media::SsimY;
using nycdesk::media::VideoRenderer;
using nycdesk::media::YPlaneQuality;
using nycdesk::media::win::ReadRendererBgraForTest;
using nycdesk::media::win::RendererSharedHandleForTest;
using nycdesk::media::win::SetRendererFrameReadyCallback;

struct FrameReadyState {
  int calls = 0;
  std::int64_t texture_id = -1;
};

void OnFrameReady(void* ctx, std::int64_t texture_id) {
  auto* state = static_cast<FrameReadyState*>(ctx);
  if (state != nullptr) {
    ++state->calls;
    state->texture_id = texture_id;
  }
}

int g_failures = 0;

void Check(bool ok, const char* what, int line) {
  if (!ok) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
    ++g_failures;
  }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)

// 生成第 frame_index 帧的 BGRA8 图案：低亮度梯度背景 + 一个移动的彩色方块。
// 背景保证 Y 全部 > 24（非黑），方块制造边缘让 SSIM 真的在比较内容而不是两张纯色。
void MakePatternBgra(std::uint32_t width, std::uint32_t height, std::uint32_t frame_index,
                     std::vector<std::uint8_t>* out) {
  out->resize(static_cast<std::size_t>(width) * height * 4u);
  const std::uint32_t box_size = 40u;
  const std::uint32_t box_x = (frame_index * 5u) % (width - box_size);
  const std::uint32_t box_y = (height - box_size) / 2u;
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      std::uint8_t* px = out->data() + static_cast<std::size_t>(y * width + x) * 4u;
      std::uint8_t b = static_cast<std::uint8_t>(32u + (y * 24u) / height);
      std::uint8_t g = static_cast<std::uint8_t>(48u + (x * 16u) / width);
      std::uint8_t r = 96;
      if (x >= box_x && x < box_x + box_size && y >= box_y && y < box_y + box_size) {
        b = 40;
        g = 70;
        r = 220;
      }
      px[0] = b;  // BGRA
      px[1] = g;
      px[2] = r;
      px[3] = 255;
    }
  }
}

// 把 BGRA 参考图编码成 NV12（复用产品同一份转换）。
void MakeNv12(const std::vector<std::uint8_t>& bgra, std::uint32_t width, std::uint32_t height,
              std::vector<std::uint8_t>* nv12, Nv12Layout* layout) {
  CHECK(ComputeNv12Layout(width, height, layout));
  nv12->resize(layout->size);
  const Status status = BgraToNv12(ByteSpan{bgra.data(), bgra.size()}, width * 4u, width, height, nv12->data(),
                                   nv12->size());
  CHECK(IsOk(status));
}

FrameBuffer MakeFrame(std::vector<std::uint8_t>* bytes, std::uint32_t width, std::uint32_t height,
                      std::uint32_t stride, PixelFmt format) {
  FrameBuffer frame{};
  frame.data = bytes->data();
  frame.capacity = bytes->size();
  frame.size = bytes->size();
  frame.width = static_cast<std::uint16_t>(width);
  frame.height = static_cast<std::uint16_t>(height);
  frame.stride = stride;
  frame.format = format;
  return frame;
}

}  // namespace

int main() {
  // 1) 工厂 + 未 Init 的 Present 必须被拒。
  VideoRenderer* renderer = nullptr;
  CHECK(IsOk(CreateVideoRenderer(&renderer)));
  CHECK(renderer != nullptr);
  if (renderer == nullptr) {
    std::fprintf(stderr, "renderer 创建失败，后续用例跳过\n");
    return 1;
  }
  {
    FrameBuffer empty{};
    CHECK(renderer->Present(empty) == Status::InvalidArgument);
  }

  // 2) Init 后共享纹理句柄必须非 0。
  const std::uint32_t width = 320;
  const std::uint32_t height = 240;
  RenderTarget target{};
  target.native_handle = 1;
  target.width = static_cast<std::uint16_t>(width);
  target.height = static_cast<std::uint16_t>(height);
  CHECK(IsOk(renderer->Init(target)));
  const std::uint64_t shared_handle = RendererSharedHandleForTest(renderer);
  std::printf("shared_handle = 0x%llx\n", static_cast<unsigned long long>(shared_handle));
  CHECK(shared_handle != 0u);

  // 3) BGRA 往返逐字节一致（直接路径，证明 CopySubresourceRegion 的 box/stride 正确）。
  std::vector<std::uint8_t> bgra;
  MakePatternBgra(width, height, 0, &bgra);
  FrameBuffer bgra_frame = MakeFrame(&bgra, width, height, width * 4u, PixelFmt::BGRA8);
  CHECK(IsOk(renderer->Present(bgra_frame)));
  {
    std::vector<std::uint8_t> back;
    std::uint32_t back_w = 0;
    std::uint32_t back_h = 0;
    std::uint32_t back_stride = 0;
    CHECK(IsOk(ReadRendererBgraForTest(renderer, &back, &back_w, &back_h, &back_stride)));
    CHECK(back_w == width);
    CHECK(back_h == height);
    CHECK(back_stride == width * 4u);
    CHECK(back.size() == bgra.size());
    CHECK(back.size() == bgra.size() && std::memcmp(back.data(), bgra.data(), bgra.size()) == 0);
  }

  // 4) NV12 60 帧：SSIM ≥ 0.998，非黑占比 > 0.9。
  {
    YPlaneQuality totals{};
    std::vector<std::uint8_t> nv12;
    Nv12Layout layout{};
    std::vector<std::uint8_t> decoded_bgra;
    std::vector<std::uint8_t> decoded_nv12;
    for (std::uint32_t frame_index = 0; frame_index < 60u; ++frame_index) {
      MakePatternBgra(width, height, frame_index, &bgra);
      MakeNv12(bgra, width, height, &nv12, &layout);
      FrameBuffer frame = MakeFrame(&nv12, width, height, layout.y_stride, PixelFmt::NV12);
      const Status present_status = renderer->Present(frame);
      if (!IsOk(present_status)) {
        std::printf("nv12 present[%u] = %s\n", frame_index, StatusName(present_status));
      }
      CHECK(IsOk(present_status));

      std::uint32_t back_w = 0;
      std::uint32_t back_h = 0;
      std::uint32_t back_stride = 0;
      const Status read_status =
          ReadRendererBgraForTest(renderer, &decoded_bgra, &back_w, &back_h, &back_stride);
      if (!IsOk(read_status)) {
        std::printf("nv12 readback[%u] = %s\n", frame_index, StatusName(read_status));
      }
      CHECK(IsOk(read_status));
      CHECK(back_w == width && back_h == height);

      Nv12Layout decoded_layout{};
      MakeNv12(decoded_bgra, width, height, &decoded_nv12, &decoded_layout);
      AccumulateYPlane(decoded_nv12.data() + decoded_layout.y_offset, decoded_layout.y_stride,
                       nv12.data() + layout.y_offset, layout.y_stride, width, height, &totals);
    }
    const double ssim = SsimY(totals);
    const double non_black = NonBlackRatioY(totals);
    std::printf("NV12 60 frames: ssim=%.6f non_black=%.4f\n", ssim, non_black);
    CHECK(ssim >= 0.998);
    CHECK(non_black > 0.9);
  }

  // 5) Resize 后仍可 Present，句柄重建且回读尺寸正确。
  {
    const std::uint32_t resized_w = 400;
    const std::uint32_t resized_h = 300;
    CHECK(IsOk(renderer->Resize(static_cast<std::uint16_t>(resized_w), static_cast<std::uint16_t>(resized_h))));
    CHECK(RendererSharedHandleForTest(renderer) != 0u);

    std::vector<std::uint8_t> resized_bgra;
    MakePatternBgra(resized_w, resized_h, 7, &resized_bgra);
    std::vector<std::uint8_t> nv12;
    Nv12Layout layout{};
    MakeNv12(resized_bgra, resized_w, resized_h, &nv12, &layout);
    FrameBuffer frame = MakeFrame(&nv12, resized_w, resized_h, layout.y_stride, PixelFmt::NV12);
    CHECK(IsOk(renderer->Present(frame)));

    std::vector<std::uint8_t> back;
    std::uint32_t back_w = 0;
    std::uint32_t back_h = 0;
    std::uint32_t back_stride = 0;
    CHECK(IsOk(ReadRendererBgraForTest(renderer, &back, &back_w, &back_h, &back_stride)));
    CHECK(back_w == resized_w);
    CHECK(back_h == resized_h);
    CHECK(back_stride == resized_w * 4u);
  }

  // 6) 坏帧必须被拒，且错误码可区分「参数错」和「格式不支持」。
  {
    FrameBuffer bad{};
    bad.format = PixelFmt::BGRA8;
    bad.width = static_cast<std::uint16_t>(width);
    bad.height = static_cast<std::uint16_t>(height);
    bad.stride = width * 4u;
    bad.size = width * height * 4u;
    bad.data = nullptr;
    CHECK(renderer->Present(bad) == Status::InvalidArgument);

    std::vector<std::uint8_t> tiny_bytes(16, 0);
    FrameBuffer short_frame = MakeFrame(&tiny_bytes, width, height, width * 4u, PixelFmt::BGRA8);
    CHECK(renderer->Present(short_frame) == Status::InvalidArgument);

    std::vector<std::uint8_t> odd(321u * 240u * 3u / 2u, 0);
    FrameBuffer odd_frame = MakeFrame(&odd, 321, 240, 321, PixelFmt::NV12);
    CHECK(renderer->Present(odd_frame) == Status::InvalidArgument);

    std::vector<std::uint8_t> rgba;
    MakePatternBgra(width, height, 0, &rgba);
    FrameBuffer rgba_frame = MakeFrame(&rgba, width, height, width * 4u, PixelFmt::RGBA8);
    CHECK(renderer->Present(rgba_frame) == Status::NotSupported);
  }

  // 7) Shutdown 之后 Present 非 Ok；重复 Shutdown 不崩。
  {
    FrameBuffer frame = MakeFrame(&bgra, width, height, width * 4u, PixelFmt::BGRA8);
    renderer->Shutdown();
    CHECK(renderer->Present(frame) != Status::Ok);
    renderer->Shutdown();
  }
  delete renderer;

  // 8) W2.4 用的 C 入口：创建/销毁不崩。
  {
    void* raw = CreateRendererForTexture(7);
    CHECK(raw != nullptr);
    DestroyRendererForTexture(raw);
    DestroyRendererForTexture(nullptr);
  }

  // 9) frame pump：Present 成功写共享纹理后必须同步回调一次，且带回注册时的
  //    texture token（W2.4：Dart 用它定位引擎纹理 id）。
  {
    void* raw = CreateRendererForTexture(99);
    CHECK(raw != nullptr);
    if (raw != nullptr) {
      auto* frame_renderer = static_cast<VideoRenderer*>(raw);
      RenderTarget frame_target{};
      frame_target.native_handle = 99;
      frame_target.width = 32;
      frame_target.height = 32;
      CHECK(IsOk(frame_renderer->Init(frame_target)));

      FrameReadyState state;
      SetRendererFrameReadyCallback(raw, OnFrameReady, &state);
      std::vector<std::uint8_t> frame_pixels(32u * 32u * 4u, 0x80u);
      FrameBuffer frame{};
      frame.data = frame_pixels.data();
      frame.size = frame_pixels.size();
      frame.width = 32;
      frame.height = 32;
      frame.stride = 32u * 4u;
      frame.format = PixelFmt::BGRA8;
      CHECK(IsOk(frame_renderer->Present(frame)));
      CHECK(state.calls == 1);
      CHECK(state.texture_id == 99);

      frame_renderer->Shutdown();
      DestroyRendererForTexture(raw);
    }
  }

  if (g_failures == 0) {
    std::printf("PASS: render_win\n");
    return 0;
  }
  std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
  return 1;
}
