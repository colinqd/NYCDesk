// B2 黑帧检测单测：四种判定全覆盖 + 两个「防止阈值只杀黑」的反转用例。
//
// 关键回归点（QA/评审最容易挑的地方）：
//   * 纯白必须判 Content —— 只按亮度均值判黑会把白屏也算黑，导致疯狂降级；
//   * 合法的全黑像素（0,0,0,255）必须判 UniformBlack（QA F6）——
//     第一版把「采样全 0」判成 NoData，结果锁屏/全屏独占/深色界面永远不触发回退，
//     黑屏不可恢复，正好踩中 P0 的「可见性优先」红线；
//   * 缓冲不合法（少 1 字节 / stride 装不下一行）必须判 NoData，不能当黑屏去降级；
//   * 7px 条纹在**任意相位**都必须判 Content —— 单一固定步长会在相位对齐时整列漏采（采样共振）；
//   * 单像素噪点不能翻转判定；
//   * NV12 只读 Y 平面（UV 全是脏数据也不影响结论）；
//   * stride 尾部 padding 必须被跳过（脏 padding 不能污染采样）。

#include <chrono>
#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/black_frame.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::FrameVerdict;
using nycdesk::MakeSpan;
using nycdesk::PixelFmt;

struct Frame {
  std::vector<std::uint8_t> bytes;
  std::uint16_t width{0};
  std::uint16_t height{0};
  std::uint32_t stride{0};
};

// 构造 32 位像素帧：c0/c1/c2 按**内存顺序**写入（BGRA 就是 B,G,R；RGBA 就是 R,G,B）。
Frame MakeFrame32(PixelFmt format, std::uint16_t width, std::uint16_t height, std::uint8_t c0, std::uint8_t c1,
                  std::uint8_t c2) {
  Frame frame;
  frame.width = width;
  frame.height = height;
  frame.stride = static_cast<std::uint32_t>(width) * 4u;
  frame.bytes.assign(static_cast<std::size_t>(frame.stride) * height, 0);
  for (std::uint16_t y = 0; y < height; ++y) {
    for (std::uint16_t x = 0; x < width; ++x) {
      std::size_t offset = static_cast<std::size_t>(y) * frame.stride + static_cast<std::size_t>(x) * 4u;
      frame.bytes[offset + 0] = c0;
      frame.bytes[offset + 1] = c1;
      frame.bytes[offset + 2] = c2;
      frame.bytes[offset + 3] = 0xFF;  // alpha 不参与亮度计算
    }
  }
  (void)format;
  return frame;
}

// 构造 NV12 帧：Y 平面全 fill_y，UV 平面全 fill_uv。
Frame MakeNv12(std::uint16_t width, std::uint16_t height, std::uint8_t fill_y, std::uint8_t fill_uv) {
  Frame frame;
  frame.width = width;
  frame.height = height;
  frame.stride = width;  // NV12 的 Y 行宽 = 宽
  const std::size_t y_plane = static_cast<std::size_t>(width) * height;
  frame.bytes.assign(y_plane - y_plane % 2 + y_plane / 2, 0);
  for (std::size_t index = 0; index < y_plane; ++index) {
    frame.bytes[index] = fill_y;
  }
  for (std::size_t index = y_plane; index < frame.bytes.size(); ++index) {
    frame.bytes[index] = fill_uv;
  }
  return frame;
}

// 构造「上 top_rows 行纯色 top、其余纯色 bottom」的帧（高度必须能被看清楚，别用 64x48 这种小图：
// 小图上「只扫顶部」和「扫全高」差别看不出来，正是这个缺陷能活到现在的原因）。
Frame MakeFrame32HorizontalSplit(PixelFmt format, std::uint16_t width, std::uint16_t height,
                                 std::uint32_t top_rows, std::uint8_t top_value, std::uint8_t bottom_value) {
  Frame frame;
  frame.width = width;
  frame.height = height;
  frame.stride = static_cast<std::uint32_t>(width) * 4u;
  frame.bytes.assign(static_cast<std::size_t>(frame.stride) * height, 0);
  for (std::uint16_t y = 0; y < height; ++y) {
    const std::uint8_t value = (y < top_rows) ? top_value : bottom_value;
    for (std::uint16_t x = 0; x < width; ++x) {
      std::size_t offset = static_cast<std::size_t>(y) * frame.stride + static_cast<std::size_t>(x) * 4u;
      // BGRA / RGBA 中性灰时通道序不影响亮度，所以这里三个通道给同一个值。
      frame.bytes[offset + 0] = value;
      frame.bytes[offset + 1] = value;
      frame.bytes[offset + 2] = value;
      frame.bytes[offset + 3] = 0xFF;
    }
  }
  (void)format;
  return frame;
}

ByteSpan Span(const Frame& frame) { return MakeSpan(frame.bytes.data(), frame.bytes.size()); }


}  // namespace

TEST(black_frame_uniform_black_is_uniform_black) {
  nycdesk::BlackFrameDetector detector;
  const Frame frame = MakeFrame32(PixelFmt::BGRA8, 64, 48, 16, 16, 16);
  CHECK_EQ(detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8),
           FrameVerdict::UniformBlack);
  CHECK_NEAR(detector.stats().last_non_black_ratio, 0.0, 1e-6);
}

TEST(black_frame_legal_all_black_is_uniform_black) {
  // QA F6 的原始复现：0,0,0,255 是**完全合法**的全黑画面（alpha 不参与亮度），
  // 必须触发回退。第一版把它判成 NoData，等于「屏幕真的黑了反而不降级」。
  nycdesk::BlackFrameDetector detector;
  const Frame opaque_black = MakeFrame32(PixelFmt::BGRA8, 64, 48, 0, 0, 0);
  CHECK_EQ(detector.Inspect(Span(opaque_black), opaque_black.width, opaque_black.height, opaque_black.stride,
                            PixelFmt::BGRA8),
           FrameVerdict::UniformBlack);
  CHECK_NEAR(detector.stats().last_non_black_ratio, 0.0, 1e-6);

  // 连「像素全 0」也算黑：0 是合法像素值，只有 buffer 不合法才是 NoData。
  Frame zeros = opaque_black;
  for (std::size_t index = 3; index < zeros.bytes.size(); index += 4) {
    zeros.bytes[index] = 0;  // alpha 也清 0
  }
  CHECK_EQ(detector.Inspect(Span(zeros), zeros.width, zeros.height, zeros.stride, PixelFmt::BGRA8),
           FrameVerdict::UniformBlack);
}

TEST(black_frame_seven_px_stripes_are_content_at_any_phase) {
  // 7px 亮条纹 / 7px 暗条纹，亮度 14%（luma=36 > luma_black=16）。
  // 单一步长 7 在相位合适时每一列都落在同一种像素上 → 整帧被漏采成「全黑」。
  // 双素数（7/11）+ 逐行相位必须让 14 个相位全部判 Content。
  constexpr std::uint16_t kWidth = 448;   // 32 个完整周期
  constexpr std::uint16_t kHeight = 224;
  constexpr std::uint8_t kBright = 36;    // 36/255 ≈ 14%
  for (int phase = 0; phase < 14; ++phase) {
    Frame frame;
    frame.width = kWidth;
    frame.height = kHeight;
    frame.stride = static_cast<std::uint32_t>(kWidth) * 4u;
    frame.bytes.assign(static_cast<std::size_t>(frame.stride) * kHeight, 0xFF);
    for (std::uint16_t y = 0; y < kHeight; ++y) {
      for (std::uint16_t x = 0; x < kWidth; ++x) {
        const int lane = (x + phase) % 14;
        const std::uint8_t value = lane < 7 ? kBright : 0;
        std::size_t offset = static_cast<std::size_t>(y) * frame.stride + static_cast<std::size_t>(x) * 4u;
        frame.bytes[offset + 0] = value;
        frame.bytes[offset + 1] = value;
        frame.bytes[offset + 2] = value;
        frame.bytes[offset + 3] = 0xFF;
      }
    }
    nycdesk::BlackFrameDetector detector;
    const FrameVerdict verdict =
        detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8);
    if (verdict != FrameVerdict::Content) {
      std::fprintf(stdout, "  (phase=%d ratio=%.4f mean=%.2f)\n", phase,
                   static_cast<double>(detector.stats().last_non_black_ratio),
                   static_cast<double>(detector.stats().last_luma_mean));
    }
    CHECK_EQ(verdict, FrameVerdict::Content);
    // 半个画面是亮的：非黑占比应接近 0.5（远高于 0.02 的阈值）。
    CHECK(detector.stats().last_non_black_ratio > 0.3f);
  }
}

TEST(black_frame_pure_white_is_content) {
  nycdesk::BlackFrameDetector detector;
  const Frame frame = MakeFrame32(PixelFmt::BGRA8, 64, 48, 255, 255, 255);
  // 反转用例：亮而平的画面是内容，不是黑。
  CHECK_EQ(detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8),
           FrameVerdict::Content);
  CHECK_NEAR(detector.stats().last_non_black_ratio, 1.0, 1e-6);
}

TEST(black_frame_single_noise_pixel_does_not_flip_verdict) {
  nycdesk::BlackFrameDetector detector;
  // 用 256x192（接近真实的缩略帧）：采样点够多，1 个噪点才不会被当成「一片亮」。
  // 第一版用 64x48 只有 ~70 个采样点，1 个噪点就占 1.4%，与 2% 阈值贴得太近；
  // 改成双素数采样后采样点更少（~48），这个夹具自己就失真了，所以放大到真实量级。
  //
  // ⚠ 夹具下限（别改小）：有效采样点必须 ≥ 500。
  //   当前口径（Stage C 全高采样 + 判据反推预算）：per_row=ceil(256/7)=37，
  //   row_step_limit=floor(192*0.02/2)=1 → 逐行都采（192 行，奇偶步长 7/11 交替）
  //   = 96*37 + 96*24 = 5856 点，1 个噪点占 0.017%，阈值 2% 的 1/117，余量 117 倍。
  //   采样点数 = f(宽, 高, 采样步长)，缩小任一维度都会让「单点噪声占比」逼近 2% 阈值，
  //   那时用例测的就不是检测算法而是夹具的统计噪声。要改尺寸必须同时给出新的采样点估计，
  //   并确认 1 个噪点的占比 ≤ 阈值/5 —— 只缩夹具、不动断言，等于偷偷放宽判据。
  Frame frame = MakeFrame32(PixelFmt::BGRA8, 256, 192, 16, 16, 16);
  // (0,0) 一定在采样点上（第 0 行相位 0、步长 7）。
  frame.bytes[0] = 255;
  frame.bytes[1] = 255;
  frame.bytes[2] = 255;
  CHECK_EQ(detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8),
           FrameVerdict::UniformBlack);
  CHECK(detector.stats().last_non_black_ratio > 0.0f);
  CHECK(detector.stats().last_non_black_ratio <= 0.02f);
}

TEST(black_frame_nv12_reads_y_plane_only) {
  nycdesk::BlackFrameDetector detector;
  // UV 全 0xFF（脏数据）：如果实现错误地读了 UV，就会判成 Content。
  const Frame black_y = MakeNv12(64, 48, 16, 0xFF);
  CHECK_EQ(detector.Inspect(Span(black_y), black_y.width, black_y.height, black_y.stride, PixelFmt::NV12),
           FrameVerdict::UniformBlack);

  // Y 平面下半亮：必须是 Content（证明 Y 平面确实被读了）。
  Frame bright_y = MakeNv12(64, 48, 16, 0x00);
  for (std::uint16_t y = 24; y < 48; ++y) {
    for (std::uint16_t x = 0; x < 64; ++x) {
      bright_y.bytes[static_cast<std::size_t>(y) * bright_y.stride + x] = 200;
    }
  }
  CHECK_EQ(detector.Inspect(Span(bright_y), bright_y.width, bright_y.height, bright_y.stride, PixelFmt::NV12),
           FrameVerdict::Content);
}

TEST(black_frame_channel_order_is_respected) {
  // 同一个语义颜色（纯蓝）在两种排布下的字节序不同，但算出的亮度必须相同：
  //   BGRA 的字节是 B,G,R → 纯蓝 = {255,0,0}
  //   RGBA 的字节是 R,G,B → 纯蓝 = {0,0,255}
  // 如果实现把两种格式当同一种读，这两个均值就会一个 29、一个 77。
  nycdesk::BlackFrameDetector bgra_detector;
  const Frame bgra_blue = MakeFrame32(PixelFmt::BGRA8, 64, 48, 255, 0, 0);
  bgra_detector.Inspect(Span(bgra_blue), bgra_blue.width, bgra_blue.height, bgra_blue.stride, PixelFmt::BGRA8);

  nycdesk::BlackFrameDetector rgba_detector;
  const Frame rgba_blue = MakeFrame32(PixelFmt::RGBA8, 64, 48, 0, 0, 255);
  rgba_detector.Inspect(Span(rgba_blue), rgba_blue.width, rgba_blue.height, rgba_blue.stride, PixelFmt::RGBA8);

  CHECK_NEAR(bgra_detector.stats().last_luma_mean, 29.0, 1.0);
  CHECK_NEAR(rgba_detector.stats().last_luma_mean, 29.0, 1.0);
  CHECK_NEAR(bgra_detector.stats().last_luma_mean, rgba_detector.stats().last_luma_mean, 1e-6);

  // 纯红：BGRA {0,0,255} / RGBA {255,0,0} → 两者都 ≈ 77。
  nycdesk::BlackFrameDetector bgra_red_detector;
  const Frame bgra_red = MakeFrame32(PixelFmt::BGRA8, 64, 48, 0, 0, 255);
  bgra_red_detector.Inspect(Span(bgra_red), bgra_red.width, bgra_red.height, bgra_red.stride, PixelFmt::BGRA8);
  nycdesk::BlackFrameDetector rgba_red_detector;
  const Frame rgba_red = MakeFrame32(PixelFmt::RGBA8, 64, 48, 255, 0, 0);
  rgba_red_detector.Inspect(Span(rgba_red), rgba_red.width, rgba_red.height, rgba_red.stride, PixelFmt::RGBA8);
  CHECK_NEAR(bgra_red_detector.stats().last_luma_mean, 77.0, 1.0);
  CHECK_NEAR(rgba_red_detector.stats().last_luma_mean, 77.0, 1.0);
}

TEST(black_frame_stride_padding_is_skipped) {
  nycdesk::BlackFrameDetector detector;
  Frame frame;
  frame.width = 32;
  frame.height = 16;
  frame.stride = 32u * 4u + 16u;  // 每行多 16 字节 padding
  frame.bytes.assign(static_cast<std::size_t>(frame.stride) * frame.height, 0xFF);  // padding 是白的
  for (std::uint16_t y = 0; y < frame.height; ++y) {
    for (std::uint16_t x = 0; x < frame.width; ++x) {
      std::size_t offset = static_cast<std::size_t>(y) * frame.stride + static_cast<std::size_t>(x) * 4u;
      frame.bytes[offset + 0] = 16;
      frame.bytes[offset + 1] = 16;
      frame.bytes[offset + 2] = 16;
      frame.bytes[offset + 3] = 0xFF;
    }
  }
  // padding 若被误读，就会判 Content；正确实现必须只读像素区。
  CHECK_EQ(detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8),
           FrameVerdict::UniformBlack);
}

TEST(black_frame_short_buffer_is_no_data) {
  // QA F6：只少 1 字节也是「缓冲不合法」——不能当黑屏（否则会一路降级到 GDI 还是黑）。
  nycdesk::BlackFrameDetector detector;
  Frame frame = MakeFrame32(PixelFmt::BGRA8, 64, 48, 16, 16, 16);
  frame.bytes.resize(frame.bytes.size() - 1);
  CHECK_EQ(detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8),
           FrameVerdict::NoData);

  // 少一整行同样 NoData。
  Frame short_row = MakeFrame32(PixelFmt::BGRA8, 64, 48, 16, 16, 16);
  short_row.bytes.resize(short_row.bytes.size() - short_row.stride);
  CHECK_EQ(detector.Inspect(Span(short_row), short_row.width, short_row.height, short_row.stride, PixelFmt::BGRA8),
           FrameVerdict::NoData);
}

TEST(black_frame_zero_sizes_are_blank_surface) {
  // width/height 为 0 是「surface 描述为空」（捕获对象没建起来），与缓冲不合法区分开。
  nycdesk::BlackFrameDetector detector;
  Frame frame = MakeFrame32(PixelFmt::BGRA8, 64, 48, 16, 16, 16);
  CHECK_EQ(detector.Inspect(Span(frame), 0, 48, frame.stride, PixelFmt::BGRA8), FrameVerdict::BlankSurface);
  CHECK_EQ(detector.Inspect(Span(frame), 64, 0, frame.stride, PixelFmt::BGRA8), FrameVerdict::BlankSurface);
}

TEST(black_frame_stride_smaller_than_row_is_no_data) {
  // stride 装不下一行（行宽 64*4=256，stride 只有 200）→ 缓冲不合法 → NoData。
  nycdesk::BlackFrameDetector detector;
  const Frame frame = MakeFrame32(PixelFmt::BGRA8, 64, 48, 16, 16, 16);
  CHECK_EQ(detector.Inspect(Span(frame), 64, 48, 200, PixelFmt::BGRA8), FrameVerdict::NoData);
}

TEST(black_frame_empty_span_is_no_data) {
  nycdesk::BlackFrameDetector detector;
  const ByteSpan empty;
  CHECK_EQ(detector.Inspect(empty, 64, 48, 256, PixelFmt::BGRA8), FrameVerdict::NoData);
  const std::vector<std::uint8_t> nothing;
  const ByteSpan zero_size = MakeSpan(nothing.data(), 0);
  CHECK_EQ(detector.Inspect(zero_size, 64, 48, 256, PixelFmt::BGRA8), FrameVerdict::NoData);
}

TEST(black_frame_stats_accumulate_then_reset) {
  nycdesk::BlackFrameDetector detector;
  const Frame black = MakeFrame32(PixelFmt::BGRA8, 64, 48, 16, 16, 16);
  detector.Inspect(Span(black), black.width, black.height, black.stride, PixelFmt::BGRA8);
  const std::uint64_t after_first = detector.stats().inspected;
  CHECK(after_first > 0);

  detector.Inspect(Span(black), black.width, black.height, black.stride, PixelFmt::BGRA8);
  CHECK_EQ(detector.stats().inspected, after_first * 2);
  CHECK_EQ(detector.stats().black, detector.stats().inspected);

  detector.Reset();
  CHECK_EQ(detector.stats().inspected, static_cast<std::uint64_t>(0));
  CHECK_EQ(detector.stats().black, static_cast<std::uint64_t>(0));
  CHECK_NEAR(detector.stats().last_luma_mean, 0.0, 1e-6);
}

TEST(black_frame_custom_config_is_honored) {
  nycdesk::BlackFrameConfig config;
  config.luma_black = 200;            // 把「黑」的门槛抬到 200
  config.min_non_black_ratio = 0.5f;  // 一半以下非黑就算黑
  nycdesk::BlackFrameDetector detector(config);
  const Frame grey = MakeFrame32(PixelFmt::BGRA8, 64, 48, 128, 128, 128);
  // luma 128 <= 200 → 全部算黑 → UniformBlack（证明配置真的生效）
  CHECK_EQ(detector.Inspect(Span(grey), grey.width, grey.height, grey.stride, PixelFmt::BGRA8),
           FrameVerdict::UniformBlack);
}

TEST(black_frame_sampling_covers_full_height) {
  // 【真缺陷回归】旧实现按 `y += x_step` 前进，1920×1080 时 max_samples=4096 只够 15 行，
  // 也就是**只扫到最上面 163 行**（19 行采样点，顶部 15%）。于是「上半屏黑、下半屏白」会被判成全黑 ——
  // 而这正是「远程画面下半部黑掉」的典型形态，黑屏回退反而不触发。
  //
  // 判别力：底部 1080-756=324 行纯白，任何合理行步进都必须采到其中若干行；
  // 期望值由**几何面积**推得（30% 白），不是从代码里抄出来的。
  constexpr std::uint16_t kWidth = 1920;
  constexpr std::uint16_t kHeight = 1080;
  constexpr std::uint32_t kTopBlackRows = 756;  // 70% 黑

  const Frame frame = MakeFrame32HorizontalSplit(PixelFmt::BGRA8, kWidth, kHeight, kTopBlackRows, 16, 255);
  nycdesk::BlackFrameDetector detector;
  const FrameVerdict verdict =
      detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8);
  // 这条用例的实测值本身就是证据（旧实现 0.0000/UniformBlack），所以无条件打印，
  // 让 ctest 日志里能直接对比「修之前/修之后」。
  std::fprintf(stdout, "  (top-black: ratio=%.4f mean=%.2f -> %s)\n",
               static_cast<double>(detector.stats().last_non_black_ratio),
               static_cast<double>(detector.stats().last_luma_mean), nycdesk::FrameVerdictName(verdict));
  CHECK_EQ(verdict, FrameVerdict::Content);
  // 30% 白 → 均匀采样下非黑比 ≈ 0.30（±0.05 是采样抖动，不是放宽阈值）。
  CHECK_NEAR(detector.stats().last_non_black_ratio, 0.30, 0.05);
}

TEST(black_frame_sampling_covers_full_height_reverse) {
  // 反向用例：白在上、黑在下。
  // 旧实现只扫顶部 → 非黑比 ≈1.0（这条能过）；只修「顶部偏置」方向而把采样挪到底部 → 会变 0。
  // 所以两个方向都要断言**比例**（≈0.30），只断言 verdict 抓不住这类错误。
  constexpr std::uint16_t kWidth = 1920;
  constexpr std::uint16_t kHeight = 1080;
  constexpr std::uint32_t kTopWhiteRows = 324;  // 30% 白

  const Frame frame = MakeFrame32HorizontalSplit(PixelFmt::BGRA8, kWidth, kHeight, kTopWhiteRows, 255, 16);
  nycdesk::BlackFrameDetector detector;
  const FrameVerdict verdict =
      detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8);
  std::fprintf(stdout, "  (top-white: ratio=%.4f mean=%.2f -> %s)\n",
               static_cast<double>(detector.stats().last_non_black_ratio),
               static_cast<double>(detector.stats().last_luma_mean), nycdesk::FrameVerdictName(verdict));
  CHECK_EQ(verdict, FrameVerdict::Content);
  // 容差 ±0.05 由**采样网格**给出，不是放宽判据：
  //   1920 宽 → per_row = ceil(1920/7) = 275；不变量要 row_step <= 10 → 采 108 行（row_step=10）。
  //   324 行白 → 采到 y=0,10,…,320 共 33 行，其中偶行 275 点、奇行 175 点（步长 11），
  //   于是可分辨粒度是 1/108 ≈ 0.009，±0.05 是网格的 5.4 倍（够盖住奇偶行步长差，又挡得住方向性错误）。
  //   实测 0.3077。真正的判别力在两端：旧实现 1.0000（只扫顶部）、「修反方向」的错法 0.0000，
  //   以及底部 4%/1% 白带的用例（旧实现 0.0000），都被这个窗口挡住。
  CHECK_NEAR(detector.stats().last_non_black_ratio, 0.30, 0.05);
  CHECK(detector.stats().last_non_black_ratio < 0.9f);
}

// ---------------------------------------------------------------------------
// 薄白带可分辨性（团队裁决 2026-11-22：预算下限由判据分辨率反推）
//
// 判据 `min_non_black_ratio = 2%` 的语义是「一条高度 2% 的白带就算有内容」。
// 如果采样网格的**纵向**粒度比 2% 还粗，这条判据在自己的分辨率以下就失效了 ——
// 不是精度差一点，而是「该判 Content 的目标物测出 0」。Stage C 4096 预算、1920×1080 时
// rows_budget=14、row_step=78：底部 4% 白带（43 行）一个采样点都落不到，ratio 精确为 0.0000。
//
// 修法不是「换个更大的常数」，而是把纵向分辨率写成不变量：
//   row_step <= max(1, floor(height * min_non_black_ratio / 2))
// 预算不足时**优先**满足该不变量（预算由判据反推）。2 倍余量的含义是：
// 一条高度恰为判据阈值的白带至少要压到 2 个采样行，而不是恰好落在两行之间。
// ---------------------------------------------------------------------------

TEST(black_frame_thin_band_1080p_bottom_4pct_is_content) {
  // 裁决必测项 1：1920×1080、底部 4%（43 行）纯白 → 几何占比 0.04 > 0.02 → 必须 Content。
  constexpr std::uint16_t kWidth = 1920;
  constexpr std::uint16_t kHeight = 1080;
  constexpr std::uint32_t kBandRows = 43;  // 1080 * 4% = 43.2
  const Frame frame = MakeFrame32HorizontalSplit(PixelFmt::BGRA8, kWidth, kHeight, kHeight - kBandRows, 16, 255);
  nycdesk::BlackFrameDetector detector;
  const FrameVerdict verdict =
      detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8);
  std::fprintf(stdout, "  (1080p 底部 4%% 白带: ratio=%.4f mean=%.2f samples=%llu -> %s)\n",
               static_cast<double>(detector.stats().last_non_black_ratio),
               static_cast<double>(detector.stats().last_luma_mean),
               static_cast<unsigned long long>(detector.stats().inspected), nycdesk::FrameVerdictName(verdict));
  CHECK_EQ(verdict, FrameVerdict::Content);
  // 窗口按**几何**给：0.04 上下各留 0.02（采样网格 + 奇偶行步长差）。
  // 下界 0.02 就是判据本身，不允许再低 —— 低于它这条用例就失去意义了。
  CHECK(detector.stats().last_non_black_ratio > 0.02f);
  CHECK(detector.stats().last_non_black_ratio < 0.06f);
}

TEST(black_frame_thin_band_1080p_bottom_1pct_is_recorded) {
  // 裁决必测项 2：底部 1%（11 行）。几何占比 0.01 **已经在判据（0.02）之下**，
  // 所以允许判黑；但必须把实际值记录下来，防止「低于判据」被实现成「测出 0.05」这种反向错误。
  constexpr std::uint16_t kWidth = 1920;
  constexpr std::uint16_t kHeight = 1080;
  constexpr std::uint32_t kBandRows = 11;  // 1080 * 1% = 10.8
  const Frame frame = MakeFrame32HorizontalSplit(PixelFmt::BGRA8, kWidth, kHeight, kHeight - kBandRows, 16, 255);
  nycdesk::BlackFrameDetector detector;
  const FrameVerdict verdict =
      detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8);
  std::fprintf(stdout, "  (1080p 底部 1%% 白带: ratio=%.4f mean=%.2f samples=%llu -> %s)\n",
               static_cast<double>(detector.stats().last_non_black_ratio),
               static_cast<double>(detector.stats().last_luma_mean),
               static_cast<unsigned long long>(detector.stats().inspected), nycdesk::FrameVerdictName(verdict));
  // 判黑是允许的（几何本就低于判据），但要断言它**确实低于**判据，且没有被放大成 Content。
  CHECK_EQ(verdict, FrameVerdict::UniformBlack);
  CHECK(detector.stats().last_non_black_ratio <= 0.02f);
  CHECK(detector.stats().last_non_black_ratio >= 0.0f);
}

TEST(black_frame_thin_band_4k_bottom_4pct_is_content) {
  // 裁决必测项 3：3840×2160、底部 4%（86 行）纯白 → 必须 Content。
  // 这条是「预算必须按不变量动态算」的分水岭：4K 的 per_row=549，
  // 固定 32768 只能给 rows_budget=59 → row_step=37 → 纵向 1.71%，违反不变量（应 ≤21）。
  constexpr std::uint16_t kWidth = 3840;
  constexpr std::uint16_t kHeight = 2160;
  constexpr std::uint32_t kBandRows = 86;  // 2160 * 4% = 86.4
  const Frame frame = MakeFrame32HorizontalSplit(PixelFmt::BGRA8, kWidth, kHeight, kHeight - kBandRows, 16, 255);
  nycdesk::BlackFrameDetector detector;
  const FrameVerdict verdict =
      detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8);
  std::fprintf(stdout, "  (4K 底部 4%% 白带: ratio=%.4f mean=%.2f samples=%llu -> %s)\n",
               static_cast<double>(detector.stats().last_non_black_ratio),
               static_cast<double>(detector.stats().last_luma_mean),
               static_cast<unsigned long long>(detector.stats().inspected), nycdesk::FrameVerdictName(verdict));
  CHECK_EQ(verdict, FrameVerdict::Content);
  CHECK(detector.stats().last_non_black_ratio > 0.02f);
  CHECK(detector.stats().last_non_black_ratio < 0.06f);
}

TEST(black_frame_thin_band_640x480_bottom_10pct_is_content) {
  // 裁决必测项 4：640×480、底部 10%（48 行）纯白 → 几何占比 0.10，容差 ±0.03。
  // 小分辨率下 rows_budget 由 height 封顶（row_step 退化成 1 或 2），这种尺寸是 GDI/NV12
  // 缩略帧的常见量级，必须同样按几何比例命中。
  constexpr std::uint16_t kWidth = 640;
  constexpr std::uint16_t kHeight = 480;
  constexpr std::uint32_t kBandRows = 48;  // 480 * 10%
  const Frame frame = MakeFrame32HorizontalSplit(PixelFmt::BGRA8, kWidth, kHeight, kHeight - kBandRows, 16, 255);
  nycdesk::BlackFrameDetector detector;
  const FrameVerdict verdict =
      detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8);
  std::fprintf(stdout, "  (640x480 底部 10%% 白带: ratio=%.4f mean=%.2f samples=%llu -> %s)\n",
               static_cast<double>(detector.stats().last_non_black_ratio),
               static_cast<double>(detector.stats().last_luma_mean),
               static_cast<unsigned long long>(detector.stats().inspected), nycdesk::FrameVerdictName(verdict));
  CHECK_EQ(verdict, FrameVerdict::Content);
  CHECK_NEAR(detector.stats().last_non_black_ratio, 0.10, 0.03);
}

TEST(black_frame_thin_band_3pct_is_content_at_many_heights) {
  // 契约下界：**几何 3% 的白带在多种高度下必须全部判 Content**（QA 复验 D-1 钉住的「可靠下界 3%」）。
  //
  // 为什么下界不是 2%（判据值本身）：按误差模型，一条几何占比 ratio 的白带读数落在
  // [ratio/2, 1.5*ratio]（分子是**整数个**采样行，量化误差 ±row_step/height，而不变量保证
  // row_step/height <= ratio/2），2% 的区间是 [1%, 3%] —— **跨判据两侧**，所以必然有高度判黑。
  // 3% 的读数下界 = 3% - row_step/height，逐高度全扫（h=200..2400，2201 档）最低
  // 0.0213（910p），0 档判黑；表由 tools/hil/black_frame_sweep.py 现算，见 black_frame.hpp。
  //
  // ⚠ 断言的是「> 判据」+「>= 可推导下界 0.02」，**不是** >= 0.03：3% 白带在 1080p 上的
  //   真实读数 0.0257 —— 32 行白带只压到 3 个采样行（y=1050/1060/1070），
  //   2 个奇数行 175 点 + 1 个偶数行 275 点 → 625 / 24,237 = 0.0258。
  //   要求 >= 0.03 在算术上不可能；写死 0.025 又会被 910p 的 0.0213 打破（QA D-6）。
  struct Case {
    std::uint16_t width;
    std::uint16_t height;
  };
  // 覆盖小尺寸（GDI/NV12 缩略帧）到 4K：不同高度对应不同 row_step（480→2、720→5、1080→10、
  // 1440→14、2160→21），所以这条用例同时验证「量化误差随 row_step 变而结论不变」。
  // 910p（16:9 = 1618x910）是逐高度全扫的最低读数点（3% 档 0.0213），必须纳入 cases：
  // 否则最坏高度永远碰不到，写死地板在样本里察觉不到、契约形同虚设（QA qa-delta F-5）。
  const Case cases[] = {{1920, 1080}, {2560, 1440}, {3840, 2160},
                        {640, 480}, {1280, 720}, {1618, 910}};
  // 可推导地板提到循环外，逐案与汇总复用同一个界 —— 避免「逐案改了、汇总残留写死值」。
  const float grid_floor = 0.03f - 0.5f * 0.02f;  // pct - row_step/height 上界 = 0.02
  float lowest = 1.0f;
  for (const Case& item : cases) {
    // 白带行数 = round(height * 3%)，整数运算避免引入浮点取整差异。
    const std::uint32_t band_rows = (static_cast<std::uint32_t>(item.height) * 3u + 50u) / 100u;
    const Frame frame = MakeFrame32HorizontalSplit(PixelFmt::BGRA8, item.width, item.height,
                                                   static_cast<std::uint32_t>(item.height) - band_rows, 16, 255);
    nycdesk::BlackFrameDetector detector;
    const FrameVerdict verdict =
        detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8);
    const float ratio = detector.stats().last_non_black_ratio;
    std::fprintf(stdout, "  (底部 3%% 白带 %ux%u: %u 行 ratio=%.4f samples=%llu -> %s)\n",
                 static_cast<unsigned>(item.width), static_cast<unsigned>(item.height),
                 static_cast<unsigned>(band_rows), static_cast<double>(ratio),
                 static_cast<unsigned long long>(detector.stats().inspected),
                 nycdesk::FrameVerdictName(verdict));
    // 判据本身：几何 3% > 2%，必须 Content（这一条就是「可靠下界」的定义）。
    CHECK_EQ(verdict, FrameVerdict::Content);
    // 读数必须**严格高于**判据（0.02），否则「判 Content」只是因为 stddev 分支兜底，不是真的测到了白带。
    CHECK(ratio > 0.02f);
    // 地板按可推导的量化下界算（见循环外的 grid_floor），不写死样本里的最低值：
    // 910p 的 3% 白带只读到 0.0213（仍 Content，但会破 0.025 的写死地板）。
    // row_step/height <= min_non_black_ratio/2 是不变量，这里直接复用同一个界。
    CHECK(ratio >= grid_floor);
    // 上界：量化误差最多 +1 个采样行，3% + 1% = 4% 已是理论极值，5% 挡住「比例被放大」的错法。
    CHECK(ratio <= 0.05f);
    if (ratio < lowest) {
      lowest = ratio;
    }
  }
  std::fprintf(stdout, "  (3%% 白带最低读数 %.4f，判据 0.02，余量 %.4f)\n", static_cast<double>(lowest),
               static_cast<double>(lowest) - 0.02);
  // 汇总地板与逐案地板共用同一个可推导界（0.02），不再写死 0.025：
  // 910p 读数 0.0213 会破 0.025，但满足 0.02 —— 这正是 D-6 要钉住的最坏高度。
  CHECK(lowest >= grid_floor);
}

TEST(black_frame_invariant_overrides_small_baseline) {
  // 裁决必测项：**不变量优先于基准预算**。
  // 把 sample_budget 压到 4096（旧默认值），同一张 1080p 底部 4% 白带的图必须仍然判 Content：
  //   per_row=275，不变量要 108 行 → 预算被顶到 108*275=29700 > 4096。
  // 判别力：这条用例在旧实现上是**红**的（实测 ratio=0.0000 / UniformBlack，samples=3144），
  // 现在是绿的 —— 红绿翻转完全由「不变量是否优先」决定，不是由常数大小决定。
  constexpr std::uint16_t kWidth = 1920;
  constexpr std::uint16_t kHeight = 1080;
  constexpr std::uint32_t kBandRows = 43;
  const Frame frame = MakeFrame32HorizontalSplit(PixelFmt::BGRA8, kWidth, kHeight, kHeight - kBandRows, 16, 255);

  nycdesk::BlackFrameConfig small_baseline;
  small_baseline.sample_budget = 4096;  // 旧默认：单靠它只够 14 行
  nycdesk::BlackFrameDetector detector(small_baseline);
  const FrameVerdict verdict =
      detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8);
  std::fprintf(stdout, "  (预算 4096 但底部 4%% 白带: ratio=%.4f samples=%llu -> %s)\n",
               static_cast<double>(detector.stats().last_non_black_ratio),
               static_cast<unsigned long long>(detector.stats().inspected), nycdesk::FrameVerdictName(verdict));
  CHECK_EQ(verdict, FrameVerdict::Content);
  CHECK(detector.stats().last_non_black_ratio > 0.02f);
  CHECK(detector.stats().last_non_black_ratio < 0.06f);

  // 同一条结论的另一种说法：预算 4096 与默认 32768 在这张图上给出**同样的**垂直分辨率
  // （都由不变量 108 行决定），所以采样点数也必须相同。写死「预算 = 配置值」会在这里露馅。
  nycdesk::BlackFrameDetector default_detector;
  (void)default_detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8);
  CHECK_EQ(detector.stats().inspected, default_detector.stats().inspected);
}

TEST(black_frame_sample_budget_is_dynamic_not_a_fixed_cap) {
  // 裁决必测项 3 的可执行形式：**32768 只是 1080p 档位，不是「全部」**。
  //   1080p：不变量要 108 行 × 275 = 29,700 ≤ 32,768 → 基准预算够用，**预算** 32,768（实采 24,237）；
  //   4K   ：不变量要 103 行 × 549 = 56,547 > 32,768 → 预算必须被顶上去，实采必然 > 32,768（46,330）。
  // 如果实现把预算写死成 32768，4K 这条断言会直接红。
  const Frame hd = MakeFrame32(PixelFmt::BGRA8, 1920, 1080, 16, 16, 16);
  nycdesk::BlackFrameDetector hd_detector;
  (void)hd_detector.Inspect(Span(hd), hd.width, hd.height, hd.stride, PixelFmt::BGRA8);
  const std::uint64_t hd_samples = hd_detector.stats().inspected;

  const Frame uhd = MakeFrame32(PixelFmt::BGRA8, 3840, 2160, 16, 16, 16);
  nycdesk::BlackFrameDetector uhd_detector;
  (void)uhd_detector.Inspect(Span(uhd), uhd.width, uhd.height, uhd.stride, PixelFmt::BGRA8);
  const std::uint64_t uhd_samples = uhd_detector.stats().inspected;

  std::fprintf(stdout, "  (实采点数: 1080p %llu / 4K %llu)\n",
               static_cast<unsigned long long>(hd_samples), static_cast<unsigned long long>(uhd_samples));
  // 1080p 由基准档位封顶：不变量只需要 29,700 点预算，实际采到的点数不该超出去。
  CHECK(hd_samples <= 32768);
  CHECK(hd_samples >= 20000);  // 也不能缩水（108 行 × 平均 ~225 点）
  // 4K 必须突破 32768（不变量反推**预算** 56,547），但也不该无谓翻倍
  // （**实采** 46,330 点 —— 预算与实际采样点不是一个数：奇数行换步长 11，行内点数低于 per_row 封顶）。
  CHECK(uhd_samples > 32768);
  CHECK(uhd_samples <= 65536);
}

TEST(black_frame_inspect_cost_stays_negligible) {
  // 预算放大了就必须证明付得起：给出 1080p / 4K 单帧 Inspect 的实测耗时（微秒）。
  //   30fps 的单帧预算是 33,333 µs —— 这里只断言这条**物理边界**，不卡具体微秒数：
  //   卡具体值等于给自己造 flaky（机器负载、Debug/Release 差 3~5 倍都会让它抖）。
  //   ⚠ 打印值随构建类型变化：ctest 跑的是 Debug（无优化），-O2 会低一个档；
  //     报告里两个数都要给，别用 Debug 的数字冒充发布性能。
  auto measure_us = [](const Frame& frame, int rounds) -> double {
    nycdesk::BlackFrameDetector detector;
    const auto begin = std::chrono::steady_clock::now();
    for (int index = 0; index < rounds; ++index) {
      (void)detector.Inspect(Span(frame), frame.width, frame.height, frame.stride, PixelFmt::BGRA8);
    }
    const auto end = std::chrono::steady_clock::now();
    const double total_us = std::chrono::duration<double, std::micro>(end - begin).count();
    return total_us / static_cast<double>(rounds);
  };

  constexpr int kRounds = 30;  // 30 帧 = 1 秒 @30fps，样本量够压住计时抖动
  const Frame hd = MakeFrame32(PixelFmt::BGRA8, 1920, 1080, 16, 16, 16);
  const Frame uhd = MakeFrame32(PixelFmt::BGRA8, 3840, 2160, 16, 16, 16);
  const double hd_us = measure_us(hd, kRounds);
  const double uhd_us = measure_us(uhd, kRounds);
  std::fprintf(stdout, "  (单帧 Inspect: 1080p %.1f us / 4K %.1f us，30fps 单帧预算 33333 us)\n", hd_us, uhd_us);
  CHECK(hd_us > 0.0);
  CHECK(uhd_us > 0.0);
  CHECK(hd_us < 33333.0);
  CHECK(uhd_us < 33333.0);
}

TEST(black_frame_verdict_names_are_stable) {
  CHECK_EQ(std::string(nycdesk::FrameVerdictName(FrameVerdict::Content)), std::string("Content"));
  CHECK_EQ(std::string(nycdesk::FrameVerdictName(FrameVerdict::UniformBlack)), std::string("UniformBlack"));
  CHECK_EQ(std::string(nycdesk::FrameVerdictName(FrameVerdict::NoData)), std::string("NoData"));
  CHECK_EQ(std::string(nycdesk::FrameVerdictName(FrameVerdict::BlankSurface)), std::string("BlankSurface"));
}
