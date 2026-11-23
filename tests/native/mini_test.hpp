// NYCDesk 自研 C++ 单测框架（不引入 gtest/catch2：离线环境不允许联网取依赖）。
//
// 能力刻意做小：TEST(name) 注册 + CHECK / CHECK_EQ / CHECK_NE / CHECK_NEAR / CHECK_THROWS，
// 失败打印 file:line 与两侧实际值。一个二进制跑全部用例，退出码 = 失败用例数（0 = 全绿）。
//
// 命名约定：用例名以所属套件为前缀（如 black_frame_uniform_black），
// 这样 `--filter=black_frame` 天然等价于「只跑这个套件」，CTest 也按同一前缀注册。

#ifndef NYCDESK_TESTS_MINI_TEST_HPP_
#define NYCDESK_TESTS_MINI_TEST_HPP_

#include <cmath>
#include <cstdio>
#include <string>
#include <type_traits>
#include <vector>

namespace nycdesk {
namespace test {

struct Case {
  std::string name;
  void (*fn)();
};

// 函数内静态：避免静态初始化顺序问题（注册发生在 Register 第一次调用时）。
inline std::vector<Case>& Registry() {
  static std::vector<Case> cases;
  return cases;
}

inline int& FailureCount() {
  static int failures = 0;
  return failures;
}

inline std::string FormatDouble(double value) {
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer), "%.9g", value);
  return std::string(buffer);
}

// 断言失败信息里展示实参：算术/枚举给出数值，其余给占位（不要求 operator<<）。
template <typename T>
inline std::string ShowValue(const T& value) {
  if constexpr (std::is_enum<T>::value) {
    return std::to_string(static_cast<long long>(value));
  } else if constexpr (std::is_arithmetic<T>::value) {
    return FormatDouble(static_cast<double>(value));
  } else {
    (void)value;
    return std::string("<value>");
  }
}

inline void Fail(const char* file, int line, const std::string& message) {
  ++FailureCount();
  std::fprintf(stdout, "  FAIL %s:%d %s\n", file, line, message.c_str());
}

inline bool Register(const char* name, void (*fn)()) {
  Registry().push_back(Case{std::string(name), fn});
  return true;
}

// 跑全部（或按子串过滤）用例；返回失败用例数，供 main 直接当退出码。
inline int RunAll(const std::string& filter) {
  std::vector<const Case*> selected;
  for (const Case& item : Registry()) {
    if (filter.empty() || item.name.find(filter) != std::string::npos) {
      selected.push_back(&item);
    }
  }

  int failed_cases = 0;
  for (const Case* item : selected) {
    const int before = FailureCount();
    std::fprintf(stdout, "[ RUN      ] %s\n", item->name.c_str());
    item->fn();
    const int delta = FailureCount() - before;
    if (delta == 0) {
      std::fprintf(stdout, "[       OK ] %s\n", item->name.c_str());
    } else {
      ++failed_cases;
      std::fprintf(stdout, "[  FAILED  ] %s（%d 处断言失败）\n", item->name.c_str(), delta);
    }
  }

  std::fprintf(stdout, "\n用例 %zu 个，失败 %d 个，断言失败 %d 处%s\n", selected.size(), failed_cases, FailureCount(),
               selected.empty() ? "（过滤器没有匹配任何用例，按失败处理）" : "");
  if (selected.empty()) {
    return 1;
  }
  return failed_cases;
}

}  // namespace test
}  // namespace nycdesk

#define TEST(name)                                                             \
  static void nycdesk_test_##name();                                           \
  [[maybe_unused]] static const bool nycdesk_test_reg_##name =                  \
      ::nycdesk::test::Register(#name, &nycdesk_test_##name);                   \
  static void nycdesk_test_##name()

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      ::nycdesk::test::Fail(__FILE__, __LINE__, std::string("CHECK 失败: " #cond)); \
    }                                                                          \
  } while (0)

#define CHECK_EQ(actual, expected)                                                         \
  do {                                                                                     \
    const auto nycdesk_actual = (actual);                                                   \
    const auto nycdesk_expected = (expected);                                               \
    if (!(nycdesk_actual == nycdesk_expected)) {                                            \
      ::nycdesk::test::Fail(                                                                \
          __FILE__, __LINE__,                                                               \
          std::string("CHECK_EQ 失败: " #actual " == " #expected "，实际 ") +                \
              ::nycdesk::test::ShowValue(nycdesk_actual) + "，期望 " +                       \
              ::nycdesk::test::ShowValue(nycdesk_expected));                                \
    }                                                                                       \
  } while (0)

#define CHECK_NE(actual, unexpected)                                                       \
  do {                                                                                     \
    const auto nycdesk_actual = (actual);                                                   \
    const auto nycdesk_unexpected = (unexpected);                                           \
    if (nycdesk_actual == nycdesk_unexpected) {                                              \
      ::nycdesk::test::Fail(                                                                \
          __FILE__, __LINE__,                                                               \
          std::string("CHECK_NE 失败: " #actual " != " #unexpected "，两侧都是 ") +          \
              ::nycdesk::test::ShowValue(nycdesk_actual));                                  \
    }                                                                                       \
  } while (0)

#define CHECK_NEAR(actual, expected, epsilon)                                              \
  do {                                                                                     \
    const double nycdesk_actual = static_cast<double>(actual);                              \
    const double nycdesk_expected = static_cast<double>(expected);                           \
    const double nycdesk_epsilon = static_cast<double>(epsilon);                             \
    if (std::fabs(nycdesk_actual - nycdesk_expected) > nycdesk_epsilon) {                    \
      ::nycdesk::test::Fail(                                                                \
          __FILE__, __LINE__,                                                               \
          std::string("CHECK_NEAR 失败: " #actual " ≈ " #expected "，实际 ") +               \
              ::nycdesk::test::FormatDouble(nycdesk_actual) + "，期望 " +                    \
              ::nycdesk::test::FormatDouble(nycdesk_expected) + "，容差 " +                  \
              ::nycdesk::test::FormatDouble(nycdesk_epsilon));                              \
    }                                                                                       \
  } while (0)

#define CHECK_THROWS(expr)                                                     \
  do {                                                                         \
    bool nycdesk_threw = false;                                                \
    try {                                                                      \
      (void)(expr);                                                            \
    } catch (...) {                                                            \
      nycdesk_threw = true;                                                     \
    }                                                                          \
    if (!nycdesk_threw) {                                                      \
      ::nycdesk::test::Fail(__FILE__, __LINE__,                                 \
                            std::string("CHECK_THROWS 失败: " #expr " 没有抛异常"));  \
    }                                                                          \
  } while (0)

#endif  // NYCDESK_TESTS_MINI_TEST_HPP_
