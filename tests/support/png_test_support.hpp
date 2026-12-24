// 剪贴板图片头夹具（NYCD-351 N-05）：PNG 签名 + IHDR 长度/类型 + 宽高，纯字节构造。
// 放 tests/support 是因为 clipboard_header_test（MinGW）与 clipboard_win_limit_test（MSVC）
// 都要造同一份头；各抄一份会让 dup 门禁把夹具复制算成重复代码。

#ifndef NYCDESK_TESTS_SUPPORT_PNG_TEST_SUPPORT_HPP_
#define NYCDESK_TESTS_SUPPORT_PNG_TEST_SUPPORT_HPP_

#include <cstdint>
#include <cstring>
#include <vector>

namespace nycdesk {
namespace test_support {

inline std::vector<std::uint8_t> MakePngHeader(std::uint32_t width, std::uint32_t height) {
  std::vector<std::uint8_t> bytes(24, 0);
  const std::uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  std::memcpy(bytes.data(), signature, sizeof(signature));
  bytes[11] = 13;  // IHDR 长度（大端）
  std::memcpy(bytes.data() + 12, "IHDR", 4);
  bytes[16] = static_cast<std::uint8_t>(width >> 24);
  bytes[17] = static_cast<std::uint8_t>(width >> 16);
  bytes[18] = static_cast<std::uint8_t>(width >> 8);
  bytes[19] = static_cast<std::uint8_t>(width);
  bytes[20] = static_cast<std::uint8_t>(height >> 24);
  bytes[21] = static_cast<std::uint8_t>(height >> 16);
  bytes[22] = static_cast<std::uint8_t>(height >> 8);
  bytes[23] = static_cast<std::uint8_t>(height);
  return bytes;
}

}  // namespace test_support
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_SUPPORT_PNG_TEST_SUPPORT_HPP_
