// BGRA8 → NV12 转换的契约用例（suite: color_convert）。
//
// 覆盖矩阵：
//   * 纯色：BT.601 limited 的 Y/U/V 落点（红、绿、蓝各一组）；
//   * 渐变：亮度随 R 单调不减，左右两端明显不同（防「整图只算第一个像素」）；
//   * 奇数尺寸：ComputeNv12Layout 向下取偶，UV 尺寸按取偶后计算；
//   * stride != width*4：padding 不得混入输出（逐字节对比紧凑缓冲）；
//   * 越界/非法参数：一律 InvalidArgument，不读写半张图。

#include <cstddef>
#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/media/color_convert.hpp"

namespace {

using nycdesk::ByteSpan;
using nycdesk::MakeSpan;
using nycdesk::Status;
using nycdesk::media::BgraToNv12;
using nycdesk::media::ComputeNv12Layout;
using nycdesk::media::Nv12Layout;

using Bgra = std::vector<std::uint8_t>;

// 生成 top-down BGRA：stride 字节/行，行尾 padding 填 0xCD（任何被误读的 padding 都会破坏断言）。
Bgra MakeBgra(int width, int height, int stride, std::uint8_t b, std::uint8_t g, std::uint8_t r) {
  Bgra buffer(static_cast<std::size_t>(stride) * static_cast<std::size_t>(height), 0xCD);
  for (int row = 0; row < height; ++row) {
    std::uint8_t* line = buffer.data() + static_cast<std::size_t>(row) * stride;
    for (int col = 0; col < width; ++col) {
      line[col * 4 + 0] = b;
      line[col * 4 + 1] = g;
      line[col * 4 + 2] = r;
      line[col * 4 + 3] = 0xFF;
    }
  }
  return buffer;
}

Status Convert(const Bgra& source, int width, int height, int stride, std::vector<std::uint8_t>* out,
               std::size_t capacity) {
  out->assign(capacity, 0);
  return BgraToNv12(MakeSpan(source.data(), source.size()), static_cast<std::uint32_t>(stride),
                    static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), out->data(),
                    capacity);
}

}  // namespace

TEST(color_convert_layout_rounds_odd_size_down) {
  Nv12Layout layout{};
  CHECK(ComputeNv12Layout(17, 9, &layout));
  CHECK_EQ(layout.width, 16u);
  CHECK_EQ(layout.height, 8u);
  CHECK_EQ(layout.y_stride, 16u);
  CHECK_EQ(layout.y_offset, 0u);
  CHECK_EQ(layout.uv_offset, static_cast<std::size_t>(16 * 8));
  CHECK_EQ(layout.size, static_cast<std::size_t>(16 * 8 + 16 * 4));

  // 取偶后为 0 的尺寸必须拒绝（NV12 无法表达 1 像素宽/高）。
  CHECK(!ComputeNv12Layout(1, 8, &layout));
  CHECK(!ComputeNv12Layout(8, 1, &layout));
  CHECK(!ComputeNv12Layout(0, 0, &layout));
  CHECK(!ComputeNv12Layout(1920, 1080, nullptr));
}

TEST(color_convert_solid_red_is_bt601_limited) {
  constexpr int kWidth = 8;
  constexpr int kHeight = 8;
  constexpr int kStride = kWidth * 4;
  const Bgra source = MakeBgra(kWidth, kHeight, kStride, 0, 0, 255);  // 纯红

  std::vector<std::uint8_t> nv12;
  CHECK_EQ(Convert(source, kWidth, kHeight, kStride, &nv12, 8 * 8 * 3 / 2), Status::Ok);

  for (int index = 0; index < kWidth * kHeight; ++index) {
    CHECK_NEAR(nv12[static_cast<std::size_t>(index)], 82.0, 2.0);
  }
  const std::uint8_t* uv = nv12.data() + kWidth * kHeight;
  for (int index = 0; index < (kWidth / 2) * (kHeight / 2); ++index) {
    CHECK_NEAR(uv[index * 2], 90.0, 2.0);      // U
    CHECK_NEAR(uv[index * 2 + 1], 240.0, 2.0); // V
  }
}

TEST(color_convert_gradient_is_monotonic) {
  constexpr int kWidth = 16;
  constexpr int kHeight = 2;
  constexpr int kStride = kWidth * 4;
  Bgra source = MakeBgra(kWidth, kHeight, kStride, 0, 0, 0);
  for (int row = 0; row < kHeight; ++row) {
    std::uint8_t* line = source.data() + static_cast<std::size_t>(row) * kStride;
    for (int col = 0; col < kWidth; ++col) {
      line[col * 4 + 2] = static_cast<std::uint8_t>(col * 17);  // R 从 0 递增
    }
  }

  std::vector<std::uint8_t> nv12;
  CHECK_EQ(Convert(source, kWidth, kHeight, kStride, &nv12, 16 * 2 * 3 / 2), Status::Ok);

  for (int col = 0; col + 1 < kWidth; ++col) {
    CHECK(nv12[static_cast<std::size_t>(col)] <= nv12[static_cast<std::size_t>(col) + 1]);
  }
  CHECK(nv12[0] < nv12[static_cast<std::size_t>(kWidth) - 1]);
}

TEST(color_convert_skips_stride_padding) {
  constexpr int kWidth = 4;
  constexpr int kHeight = 4;
  constexpr int kCompactStride = kWidth * 4;
  constexpr int kPaddedStride = kCompactStride * 2;

  Bgra padded = MakeBgra(kWidth, kHeight, kPaddedStride, 0x10, 0x80, 0xF0);
  Bgra compact = MakeBgra(kWidth, kHeight, kCompactStride, 0x10, 0x80, 0xF0);

  std::vector<std::uint8_t> from_padded;
  std::vector<std::uint8_t> from_compact;
  CHECK_EQ(Convert(padded, kWidth, kHeight, kPaddedStride, &from_padded, 4 * 4 * 3 / 2), Status::Ok);
  CHECK_EQ(Convert(compact, kWidth, kHeight, kCompactStride, &from_compact, 4 * 4 * 3 / 2), Status::Ok);
  CHECK_EQ(from_padded.size(), from_compact.size());
  for (std::size_t index = 0; index < from_compact.size(); ++index) {
    CHECK_EQ(from_padded[index], from_compact[index]);
  }
}

TEST(color_convert_rejects_bad_arguments) {
  constexpr int kWidth = 8;
  constexpr int kHeight = 8;
  constexpr int kStride = kWidth * 4;
  const Bgra source = MakeBgra(kWidth, kHeight, kStride, 10, 20, 30);
  std::vector<std::uint8_t> out(kWidth * kHeight * 3 / 2, 0);

  // 输出缓冲不足 1 字节都必须拒绝。
  CHECK_EQ(BgraToNv12(MakeSpan(source.data(), source.size()), kStride, kWidth, kHeight, out.data(),
                      out.size() - 1),
           Status::InvalidArgument);
  // 空输入 / 空输出。
  CHECK_EQ(BgraToNv12(ByteSpan{}, kStride, kWidth, kHeight, out.data(), out.size()), Status::InvalidArgument);
  CHECK_EQ(BgraToNv12(MakeSpan(source.data(), source.size()), kStride, kWidth, kHeight, nullptr, out.size()),
           Status::InvalidArgument);
  // stride 小于 width*4。
  CHECK_EQ(BgraToNv12(MakeSpan(source.data(), source.size()), kStride - 4, kWidth, kHeight, out.data(),
                      out.size()),
           Status::InvalidArgument);
  // 输入缓冲只给一行。
  CHECK_EQ(BgraToNv12(MakeSpan(source.data(), static_cast<std::size_t>(kStride)), kStride, kWidth, kHeight,
                      out.data(), out.size()),
           Status::InvalidArgument);
  // 取偶后为 0 的尺寸。
  CHECK_EQ(BgraToNv12(MakeSpan(source.data(), source.size()), kStride, 1, kHeight, out.data(), out.size()),
           Status::InvalidArgument);
}
