// 测试用的确定性字节图案。
//
// 为什么抽出来：file_transfer_test / file_channel_test / clipboard_channel_test 三份用例
// 原本各贴一份 `Pattern()`（连乘数都各写一个 31u / 37u / 37u），dup 门禁为此记了约
// 170 token。dup 是比例制预算，用例样板重复是最容易抽掉的一块 —— 抽掉之后新增用例
// 不再吃额度，也不必为了"别撞门禁"把断言写成不自然的形状。
//
// 只保证"确定性 + 不平凡"：用例拿它比字节相等，不关心具体取值。

#ifndef NYCDESK_TESTS_SUPPORT_BYTE_PATTERN_HPP_
#define NYCDESK_TESTS_SUPPORT_BYTE_PATTERN_HPP_

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nycdesk_test {

inline std::vector<std::uint8_t> BytePattern(std::size_t size, std::uint8_t seed) {
  std::vector<std::uint8_t> out(size);
  for (std::size_t index = 0; index < size; ++index) {
    out[index] = static_cast<std::uint8_t>(seed + (index * 37u) % 251u);
  }
  return out;
}

}  // namespace nycdesk_test

#endif  // NYCDESK_TESTS_SUPPORT_BYTE_PATTERN_HPP_
