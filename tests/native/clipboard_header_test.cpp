// 剪贴板图片头解析（NYCD-351 N-05）：Describe 只读头、不整块复制，所以头解析必须自己站得住。
//
// 反向验证：去掉 PNG 签名/IHDR 校验或把 DIB 的负高度取绝对值改错，下面断言变红。

#include <cstdint>
#include <cstring>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/session/clipboard_header.hpp"
#include "png_test_support.hpp"

namespace {

using nycdesk::session::DibDimensions;
using nycdesk::session::PngDimensions;
using nycdesk::test_support::MakePngHeader;

std::vector<std::uint8_t> MakeDibHeader(std::int32_t width, std::int32_t height) {
  std::vector<std::uint8_t> bytes(40, 0);
  const std::uint32_t header_size = 40;
  std::memcpy(bytes.data(), &header_size, sizeof(header_size));
  std::memcpy(bytes.data() + 4, &width, sizeof(width));
  std::memcpy(bytes.data() + 8, &height, sizeof(height));
  return bytes;
}

}  // namespace

TEST(clipboard_png_dimensions_require_signature_and_ihdr) {
  const std::vector<std::uint8_t> valid = MakePngHeader(1920, 1080);
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  CHECK(PngDimensions(valid.data(), valid.size(), &width, &height));
  CHECK_EQ(width, 1920u);
  CHECK_EQ(height, 1080u);

  std::vector<std::uint8_t> bad_signature = valid;
  bad_signature[0] = 0;
  CHECK(!PngDimensions(bad_signature.data(), bad_signature.size(), &width, &height));

  std::vector<std::uint8_t> bad_type = valid;
  bad_type[12] = 'X';
  CHECK(!PngDimensions(bad_type.data(), bad_type.size(), &width, &height));

  std::vector<std::uint8_t> bad_length = valid;
  bad_length[11] = 12;
  CHECK(!PngDimensions(bad_length.data(), bad_length.size(), &width, &height));

  CHECK(!PngDimensions(valid.data(), 23, &width, &height));
  CHECK(!PngDimensions(nullptr, valid.size(), &width, &height));
}

TEST(clipboard_dib_dimensions_handle_top_down_and_reject_invalid) {
  const std::vector<std::uint8_t> top_down = MakeDibHeader(640, -480);
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  CHECK(DibDimensions(top_down.data(), top_down.size(), &width, &height));
  CHECK_EQ(width, 640u);
  CHECK_EQ(height, 480u);

  const std::vector<std::uint8_t> bottom_up = MakeDibHeader(800, 600);
  CHECK(DibDimensions(bottom_up.data(), bottom_up.size(), &width, &height));
  CHECK_EQ(width, 800u);
  CHECK_EQ(height, 600u);

  const std::vector<std::uint8_t> zero_width = MakeDibHeader(0, 600);
  CHECK(!DibDimensions(zero_width.data(), zero_width.size(), &width, &height));
  const std::vector<std::uint8_t> zero_height = MakeDibHeader(800, 0);
  CHECK(!DibDimensions(zero_height.data(), zero_height.size(), &width, &height));
  CHECK(!DibDimensions(bottom_up.data(), 39, &width, &height));
}
