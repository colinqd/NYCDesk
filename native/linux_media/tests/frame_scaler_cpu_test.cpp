// frame_scaler_cpu 套件：Linux 的降规格 / 可视区裁剪后端。
//
// 为什么必须有这组用例（2026-12-02）：这台机器上 Linux 宿主的 `FrameScaler` 曾经是
// nullptr，宿主照样算出 `out=960x540` 并回 ack，实际发的是整帧 —— 1:1 命中率与首帧延迟
// 都无从测量。判据落到这个套件里，就不会再靠"某次跑出来的数字"来证明这条路径存在。
//
// 三条断言的分工：
//   * 1:1：输出尺寸 == region 尺寸时必须**逐字节**等于源区域（不许有任何滤波）；
//   * 裁剪：输出尺寸 == region 尺寸但 region 不是全帧时，逐字节等于"那一块"而不是左上角；
//   * 缩放：尺寸对上且内容落在正确的象限（只验几何，不验滤波质量 —— 滤波质量的判据
//     在 NYCD-80 的 SSIM 报告里，这里不复制一份主观阈值）。

#include "mini_test.hpp"

#include <cstdint>
#include <cstring>
#include <vector>

#include "frame_scaler_cpu.hpp"

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/interfaces.hpp"

namespace {

using nycdesk::Status;
using nycdesk::media::CpuFrameScaler;
using nycdesk::media::FrameBuffer;
using nycdesk::media::SourceRegion;

constexpr std::uint32_t kSrcWidth = 64;
constexpr std::uint32_t kSrcHeight = 48;

// 构造一张可判位置的源图：像素颜色 = (x, y, x^y, 0xFF)。
// 用坐标直接编码而不是画图块：任何"行列错位"在这张图上都是立刻可见的数值差，
// 而图块状的内容在整体偏移一格时仍然"看起来一样"。
std::vector<std::uint8_t> MakeSource() {
  std::vector<std::uint8_t> src(static_cast<std::size_t>(kSrcWidth) * kSrcHeight * 4u, 0);
  for (std::uint32_t y = 0; y < kSrcHeight; ++y) {
    for (std::uint32_t x = 0; x < kSrcWidth; ++x) {
      std::uint8_t* pixel = src.data() + (static_cast<std::size_t>(y) * kSrcWidth + x) * 4u;
      pixel[0] = static_cast<std::uint8_t>(x);
      pixel[1] = static_cast<std::uint8_t>(y);
      pixel[2] = static_cast<std::uint8_t>(x ^ y);
      pixel[3] = 0xFF;
    }
  }
  return src;
}

std::vector<std::uint8_t> ExpectedRegion(const std::vector<std::uint8_t>& src,
                                         const SourceRegion& region) {
  std::vector<std::uint8_t> out(static_cast<std::size_t>(region.width) * region.height * 4u, 0);
  for (std::uint32_t y = 0; y < region.height; ++y) {
    const std::uint8_t* source_row =
        src.data() + (static_cast<std::size_t>(region.y + y) * kSrcWidth + region.x) * 4u;
    std::memcpy(out.data() + static_cast<std::size_t>(y) * region.width * 4u, source_row,
                static_cast<std::size_t>(region.width) * 4u);
  }
  return out;
}

TEST(frame_scaler_cpu_identity_copy_is_byte_exact) {
  const std::vector<std::uint8_t> src = MakeSource();
  CpuFrameScaler scaler;
  FrameBuffer out{};
  const Status scaled = scaler.Scale(src.data(), kSrcWidth, kSrcHeight, kSrcWidth * 4u,
                                     SourceRegion::Full(kSrcWidth, kSrcHeight), kSrcWidth,
                                     kSrcHeight, &out);
  CHECK(nycdesk::IsOk(scaled));
  CHECK(out.data != nullptr);
  CHECK_EQ(out.width, static_cast<std::uint16_t>(kSrcWidth));
  CHECK_EQ(out.height, static_cast<std::uint16_t>(kSrcHeight));
  CHECK_EQ(std::memcmp(out.data, src.data(), src.size()), 0);
}

TEST(frame_scaler_cpu_crop_is_byte_exact) {
  const std::vector<std::uint8_t> src = MakeSource();
  // 故意取非零起点：region 被忽略而"从左上角拷贝"的实现会让这条红。
  const SourceRegion region{16, 8, 32, 24};
  const std::vector<std::uint8_t> expected = ExpectedRegion(src, region);
  CpuFrameScaler scaler;
  FrameBuffer out{};
  const Status scaled = scaler.Scale(src.data(), kSrcWidth, kSrcHeight, kSrcWidth * 4u, region,
                                     region.width, region.height, &out);
  CHECK(nycdesk::IsOk(scaled));
  CHECK_EQ(out.width, static_cast<std::uint16_t>(region.width));
  CHECK_EQ(out.height, static_cast<std::uint16_t>(region.height));
  CHECK_EQ(std::memcmp(out.data, expected.data(), expected.size()), 0);
}

TEST(frame_scaler_cpu_downscale_maps_corner_pixels) {
  const std::vector<std::uint8_t> src = MakeSource();
  CpuFrameScaler scaler;
  FrameBuffer out{};
  const Status scaled = scaler.Scale(src.data(), kSrcWidth, kSrcHeight, kSrcWidth * 4u,
                                     SourceRegion{8, 8, 40, 32}, 20, 16, &out);
  CHECK(nycdesk::IsOk(scaled));
  CHECK_EQ(out.width, static_cast<std::uint16_t>(20));
  CHECK_EQ(out.height, static_cast<std::uint16_t>(16));
  // 几何断言：左上 / 右下两个采样点必须落在源 region 的对应角落附近（±2 个源像素，
  // 双线性的像素中心对齐会带半像素偏移）。只看"尺寸对了"在整体错位时也会绿。
  const std::uint8_t* top_left = out.data;
  const std::uint8_t* bottom_right = out.data + (static_cast<std::size_t>(out.height) - 1u) * out.stride +
                                     (static_cast<std::size_t>(out.width) - 1u) * 4u;
  CHECK(top_left[0] >= 8 && top_left[0] <= 10);    // x ≈ region.x = 8
  CHECK(top_left[1] >= 8 && top_left[1] <= 10);    // y ≈ region.y = 8
  CHECK(bottom_right[0] >= 45 && bottom_right[0] <= 47);  // x ≈ 8+40-1 = 47
  CHECK(bottom_right[1] >= 37 && bottom_right[1] <= 39);  // y ≈ 8+32-1 = 39
}

TEST(frame_scaler_cpu_rejects_bad_geometry) {
  const std::vector<std::uint8_t> src = MakeSource();
  CpuFrameScaler scaler;
  FrameBuffer out{};
  // region 越界：不能"裁到画面内"（那会让调用方以为发的是它要的那一块）。
  CHECK(scaler.Scale(src.data(), kSrcWidth, kSrcHeight, kSrcWidth * 4u,
                     SourceRegion{32, 0, 64, 8}, 64, 8, &out) == Status::InvalidArgument);
  CHECK(scaler.Scale(src.data(), kSrcWidth, kSrcHeight, kSrcWidth * 4u,
                     SourceRegion::Full(kSrcWidth, kSrcHeight), 0, 8, &out) ==
        Status::InvalidArgument);
  // stride 小于一行：读越界，必须拒收而不是按 width*4 硬读。
  CHECK(scaler.Scale(src.data(), kSrcWidth, kSrcHeight, kSrcWidth * 4u - 4u,
                     SourceRegion::Full(kSrcWidth, kSrcHeight), kSrcWidth, kSrcHeight, &out) ==
        Status::InvalidArgument);
  CHECK(scaler.Scale(nullptr, kSrcWidth, kSrcHeight, kSrcWidth * 4u,
                     SourceRegion::Full(kSrcWidth, kSrcHeight), kSrcWidth, kSrcHeight, &out) ==
        Status::InvalidArgument);
}

}  // namespace
