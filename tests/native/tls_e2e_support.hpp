// 测试专用 TLS e2e 的共用参数解析与 Dial 打印（tls_legacy_e2e_test / tls_fallback_e2e_test）。
//
// 两个可执行文件的区别只在是否覆盖 CurrentWindowsBuildNumber 与断言内容；参数解析
// 与 Dial 调用不复制第二份（dup 门禁按 token 计，复制一份就是两份额度）。

#ifndef NYCDESK_TESTS_TLS_E2E_SUPPORT_HPP_
#define NYCDESK_TESTS_TLS_E2E_SUPPORT_HPP_

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "nycdesk/signaling/signaling_client.hpp"

namespace nycdesk_test {

struct Options {
  std::string host;
  std::uint16_t port{0};
  std::string pin;
  std::string code{"123456"};
  std::string expect_version;
  std::string expect_status{"Ok"};
  bool expect_dial_fail{false};
};

inline bool ParseOptions(int argc, char** argv, Options* options) {
  for (int i = 1; i < argc; ++i) {
    const char* flag = argv[i];
    if (std::strcmp(flag, "--expect-dial-fail") == 0) {
      options->expect_dial_fail = true;
      continue;
    }
    if (i + 1 >= argc) {
      std::fprintf(stderr, "缺少参数值：%s\n", flag);
      return false;
    }
    const char* value = argv[++i];
    if (std::strcmp(flag, "--host") == 0) {
      options->host = value;
    } else if (std::strcmp(flag, "--port") == 0) {
      options->port = static_cast<std::uint16_t>(std::strtoul(value, nullptr, 10));
    } else if (std::strcmp(flag, "--pin") == 0) {
      options->pin = value;
    } else if (std::strcmp(flag, "--code") == 0) {
      options->code = value;
    } else if (std::strcmp(flag, "--expect-version") == 0) {
      options->expect_version = value;
    } else if (std::strcmp(flag, "--expect-status") == 0) {
      options->expect_status = value;
    } else {
      std::fprintf(stderr, "未知参数：%s\n", flag);
      return false;
    }
  }
  return !options->host.empty() && options->port != 0 && !options->pin.empty();
}

inline nycdesk::Status DialAndPrint(const Options& options, nycdesk::signaling::Client* client) {
  const nycdesk::Status dialed = nycdesk::signaling::DialSignaling(
      client, options.host.c_str(), options.port, options.pin, 5000);
  const std::string version(client->tls_version());
  std::printf("dial_status=%s tls_version=%s\n", nycdesk::StatusName(dialed),
              version.empty() ? "-" : version.c_str());
  return dialed;
}

// 两个 e2e 可执行文件的 main 前导（关缓冲 + 解析参数 + 打印用法 + 拨号）只写一份：
// 它们只在是否覆盖 CurrentWindowsBuildNumber 与断言内容上不同。
struct Session {
  Options options;
  nycdesk::signaling::Client client;
  nycdesk::Status dialed{};
};

inline bool StartSession(int argc, char** argv, const char* usage, Session* session) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (!ParseOptions(argc, argv, &session->options)) {
    std::fprintf(stderr, "%s", usage);
    return false;
  }
  session->dialed = DialAndPrint(session->options, &session->client);
  return true;
}

}  // namespace nycdesk_test

#endif  // NYCDESK_TESTS_TLS_E2E_SUPPORT_HPP_
