// win_media 侧 ctest 用例的共用骨架：失败计数 + 断言宏。
//
// 为什么抽出来：这四份用例（cursor_capture / device_identity / tls_loopback / session_wakelock）
// 原本各抄一份 `int g_failures` + `Check()` + 宏，dup 门禁为此稳定记了 61~66 token。
// dup 预算是全队的公共额度（2026-11-27 已只剩 59），用例样板重复是最容易抽掉的一块 ——
// 抽掉之后新增用例不再吃额度，也不必为了「别撞门禁」去把断言写成不自然的形状。
//
// 只做两件事，不做测试框架：用例本体仍然是各文件的 main()。
//   * `win_test::Check(ok, what, line)`：失败就计数并打印 file:line 与表达式原文；
//   * `win_test::Failures()`：各文件的收尾自己去拼「通过/失败」那两行（措辞各文件历史不同，
//     统一它会丢掉一些有用信息，收益不值）。
// 宏 `EXPECT` 与 `CHECK` 是同一件事的两个历史名字，两份都留着免得改一堆调用点。

#ifndef NYCDESK_WIN_MEDIA_TESTS_WIN_TEST_SUPPORT_HPP_
#define NYCDESK_WIN_MEDIA_TESTS_WIN_TEST_SUPPORT_HPP_

#include <cstdio>

namespace win_test {

inline int& Failures() noexcept {
  static int failures = 0;
  return failures;
}

inline void Check(bool ok, const char* what, int line) {
  if (!ok) {
    ++Failures();
    std::printf("  FAIL line %d: %s\n", line, what);
  }
}

// 收尾：打印一行结论并给出退出码（0 = 全绿）。各用例的 main 尾部本来就逐字相同，
// 留着它又是一份复制块 —— 抽到这里，新增用例的 main 只剩 `return win_test::Finish("x");`。
inline int Finish(const char* suite) {
  if (Failures() == 0) {
    std::printf("%s: 全部断言通过\n", suite);
    return 0;
  }
  std::printf("%s: %d 处断言失败\n", suite, Failures());
  return 1;
}

}  // namespace win_test

#define EXPECT(cond) ::win_test::Check((cond), #cond, __LINE__)
#define CHECK(cond) ::win_test::Check((cond), #cond, __LINE__)

#endif  // NYCDESK_WIN_MEDIA_TESTS_WIN_TEST_SUPPORT_HPP_
