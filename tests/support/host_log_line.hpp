// 读宿主 stdout 的三件小工具（Has / LastLine / Field）。
//
// 为什么抽到 support：只要用例断言"宿主打出的某一行说了什么"，就需要这三个函数，
// 而 host_black_frame_test.cpp 与 host_tick_span_test.cpp 各贴一份正是 dup 门禁要挡的事
// （CREW 2026-12-01：新测试必须先找 tests/support，没有就抽出来，不许再贴一遍）。
//
// 为什么取**最后一行**而不是第一行：同一行格式通常打印多次（启动行 + 降级时补报），
// 而"取第一行"读到的往往是状态变化之前的那个值 —— NYCD-133 里那正是"假健康"的读法。

#ifndef NYCDESK_TESTS_HOST_LOG_LINE_HPP_
#define NYCDESK_TESTS_HOST_LOG_LINE_HPP_

#include <cstdint>
#include <cstdlib>
#include <string>

namespace nycdesk {
namespace test {

inline bool HasLine(const std::string& log, const char* needle) {
  return log.find(needle) != std::string::npos;
}

// 所有以 [prefix] 开头的行里最后一行；没有则返回空串（断言会把它当成失败）。
inline std::string LastLine(const std::string& log, const char* prefix) {
  std::string found;
  std::size_t pos = 0;
  while ((pos = log.find(prefix, pos)) != std::string::npos) {
    const std::size_t end = log.find('\n', pos);
    found = log.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
    pos = end == std::string::npos ? log.size() : end + 1;
  }
  return found;
}

// 从一行 `k=v` 里取值（找不到就返回 fallback，断言会把它当成失败）。
inline std::uint64_t Field(const std::string& line, const char* key, std::uint64_t fallback = 0) {
  const std::string needle = std::string(key) + "=";
  const std::size_t at = line.find(needle);
  if (at == std::string::npos) {
    return fallback;
  }
  return std::strtoull(line.c_str() + at + needle.size(), nullptr, 10);
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_HOST_LOG_LINE_HPP_
