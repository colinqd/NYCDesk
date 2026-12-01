// 「字符串相等」断言的统一诊断输出：不等时把实际值与期望值都打出来。
//
// 为什么值得抽：json 与 protocol_codec 两个用例各写了一份 `CheckText`（dup 门禁 67 token），
// 差别只有换行排版 —— 两份诊断输出不一致，查失败时反而要先分辨是哪一份打的。
// 这里只放夹具，不认识被测对象。

#ifndef NYCDESK_TESTS_SUPPORT_CHECK_TEXT_HPP_
#define NYCDESK_TESTS_SUPPORT_CHECK_TEXT_HPP_

#include <cstdio>
#include <string>

#include "check.hpp"

namespace nycdesk {
namespace test_support {

inline void CheckText(const std::string& actual, const std::string& expected, const char* what) {
  if (actual != expected) {
    std::fprintf(stdout, "  (%s:\n    实际 [%s]\n    期望 [%s])\n", what, actual.c_str(),
                 expected.c_str());
  }
  CHECK(actual == expected);
}

}  // namespace test_support
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_SUPPORT_CHECK_TEXT_HPP_
