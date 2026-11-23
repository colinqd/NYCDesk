// 单测入口：汇总全部 TEST 用例，退出码 = 失败用例数。
//
// 用法：
//   nycdesk_tests                      # 全部用例
//   nycdesk_tests --filter=black_frame # 只跑名字含 black_frame 的用例
//   nycdesk_tests --list               # 只列用例名（调试用）

#include <cstdio>
#include <string>

#include "mini_test.hpp"

int main(int argc, char** argv) {
  std::string filter;
  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index];
    const std::string prefix = "--filter=";
    if (argument.rfind(prefix, 0) == 0) {
      filter = argument.substr(prefix.size());
    } else if (argument == "--list") {
      for (const nycdesk::test::Case& item : nycdesk::test::Registry()) {
        std::fprintf(stdout, "%s\n", item.name.c_str());
      }
      return 0;
    } else {
      std::fprintf(stderr, "未知参数：%s\n", argument.c_str());
      return 2;
    }
  }
  return nycdesk::test::RunAll(filter);
}
