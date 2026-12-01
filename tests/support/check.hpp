// 独立 ctest 可执行文件共用的断言夹具（CHECK / CHECK_EQ + 失败计数）。
//
// 为什么要有这一份：win_media / peer 的每个 `*_test.exe` 都在自己的文件里抄了一遍
// `int g_failures` + `Check()` + `CHECK` + `CHECK_EQ`（dup 门禁量到的就是这 60 token × N 份）。
// 抽到一处之后断言宏只有一种写法，各用例的 main 只需要 `Failures() == 0`。
//
// 纪律：只放夹具，不放任何产品逻辑，也不认识被测对象。
// 为什么是 inline 函数而不是头文件里的 static 变量：同一二进制里被多个 TU 包含时，
// inline 函数的静态局部量只有一份，计数器不会分裂成两个各自为 0 的副本。

#ifndef NYCDESK_TESTS_SUPPORT_CHECK_HPP_
#define NYCDESK_TESTS_SUPPORT_CHECK_HPP_

#include <cstdio>

namespace nycdesk {
namespace test_support {

inline int& Failures() {
  static int failures = 0;
  return failures;
}

inline void Check(bool ok, const char* what, int line) {
  if (!ok) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
    ++Failures();
  }
}

// 第二个重载给「手写具名断言」的老用例（Check(cond, "说明")）：它们不带行号，失败信息只有
// 说明本身。保留这种写法，比为了统一而重写二十多个调用点更划算。
inline void Check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++Failures();
  }
}

// 用例 main 的收尾：PASS 行 + 退出码。六份独立用例各抄了一遍这 50 token 的收尾
// （ecdsa / wheel / local_input / ffi_smoke / render_win / peer_args），彼此只差一个用例名，
// 正是该合并的形状。退出码口径不变：全过 0，有失败 1。
inline int Finish(const char* name) {
  if (Failures() == 0) {
    std::printf("PASS: %s\n", name);
    return 0;
  }
  std::fprintf(stderr, "FAILED: %s %d check(s)\n", name, Failures());
  return 1;
}

}  // namespace test_support
}  // namespace nycdesk

// tests/native 的 mini_test.hpp 自带一套 CHECK（带用例名与失败列表）。两边都包含的文件
// （json / protocol_codec 这类既用 mini_test 又用本文件诊断输出的）不能出现宏重定义，
// 所以这里让位：谁先定义谁生效，两套的口径都是「失败即计数」。
#ifndef CHECK
#define CHECK(cond) ::nycdesk::test_support::Check((cond), #cond, __LINE__)
#endif
#ifndef CHECK_EQ
#define CHECK_EQ(actual, expected) CHECK((actual) == (expected))
#endif

#endif  // NYCDESK_TESTS_SUPPORT_CHECK_HPP_
