// 测试用的整文件读写。
//
// 为什么抽出来：file_transfer_test 与 file_channel_test 各贴一份同体实现（只差函数名），
// dup 门禁按 94 token 记了一次重复。这类样板抽掉之后，新增用例不再吃 dup 额度。

#ifndef NYCDESK_TESTS_SUPPORT_FILE_IO_HPP_
#define NYCDESK_TESTS_SUPPORT_FILE_IO_HPP_

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace nycdesk_test {

inline void WriteBytes(const std::filesystem::path& path,
                       const std::vector<std::uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
}

inline std::vector<std::uint8_t> ReadBytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

}  // namespace nycdesk_test

#endif  // NYCDESK_TESTS_SUPPORT_FILE_IO_HPP_
