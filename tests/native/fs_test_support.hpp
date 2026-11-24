// 单测共用的小工具：临时目录与原始文件写入。
//
// 为什么不用系统 TEMP：本仓库的命令执行环境对 %TEMP% 的写入策略不一致
// （同一二进制在 ctest 与手工 shell 下行为不同），测试不该依赖宿主临时目录的权限。
// ctest 的 cwd 是构建目录，天然可写，所以统一在 cwd 下建独立子目录。
//
// 本头只被测试使用，不进入产品构建。

#ifndef NYCDESK_TESTS_FS_TEST_SUPPORT_HPP_
#define NYCDESK_TESTS_FS_TEST_SUPPORT_HPP_

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace nycdesk {
namespace test {

// 删除并重建 cwd 下名为 name 的子目录。
inline std::filesystem::path MakeScratchDirectory(const std::string& name) {
  std::error_code error;
  const std::filesystem::path cwd = std::filesystem::current_path(error);
  if (error) {
    return {};
  }
  const std::filesystem::path directory = cwd / name;
  std::filesystem::remove_all(directory, error);
  error.clear();
  std::filesystem::create_directories(directory, error);
  if (error) {
    return {};
  }
  return directory;
}

inline void RemoveScratchDirectory(const std::filesystem::path& directory) {
  std::error_code error;
  std::filesystem::remove_all(directory, error);
}

// 写原始字节（测试坏文件时用；产品路径只走 secure_file 的原子写）。
inline bool WriteRawFile(const std::filesystem::path& path, const std::string& content) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    return false;
  }
  output.write(content.data(), static_cast<std::streamsize>(content.size()));
  output.flush();
  return static_cast<bool>(output);
}

// 目录下的直接子项数量（断言「没有 .tmp/.lock 残留」）。
inline std::size_t CountEntries(const std::filesystem::path& directory) {
  std::error_code error;
  std::size_t count = 0;
  for (std::filesystem::directory_iterator iterator(directory, error);
       !error && iterator != std::filesystem::directory_iterator(); iterator.increment(error)) {
    ++count;
  }
  return count;
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_FS_TEST_SUPPORT_HPP_
