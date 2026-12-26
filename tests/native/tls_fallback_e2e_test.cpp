// 测试专用：Win11 上 1.3 握手失败（对端只支持 1.2）时，DialTls 必须换新 TCP 用
// 1.2-legacy 重试；对支持 1.3 的对端仍走 1.3（不降级）。
//
// 与 tls_legacy_e2e_test 的分工：那个用链接期覆盖把本机伪装成 Win10（验证 Win10 直接走
// 1.2-legacy）；这个不覆盖 OS build，走产品真实决策（Win11 先 1.3，失败再 1.2-legacy）。
//
// 用法：
//   tls_fallback_e2e_test --host 127.0.0.1 --port <port> --pin <64hex> --expect-version 1.2-legacy
//   tls_fallback_e2e_test --host 127.0.0.1 --port <port> --pin <64hex> --expect-version 1.3
//   tls_fallback_e2e_test --host 127.0.0.1 --port <port> --pin <64hex> --expect-status PinMismatch
// 退出码：0 = 断言成立；1 = 断言失败；2 = 参数错误。

#include <cstdio>
#include <string>

#include "nycdesk/signaling/signaling_client.hpp"
#include "tls_e2e_support.hpp"
#include "win_test_support.hpp"

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  nycdesk_test::Options options;
  if (!nycdesk_test::ParseOptions(argc, argv, &options)) {
    std::fprintf(stderr,
                 "用法：tls_fallback_e2e_test --host <addr> --port <port> --pin <64hex> "
                 "[--expect-version <1.3|1.2-legacy>] [--expect-status <Ok|PinMismatch>]\n");
    return 2;
  }

  nycdesk::signaling::Client client;
  const nycdesk::Status dialed = nycdesk_test::DialAndPrint(options, &client);
  const std::string version(client.tls_version());
  CHECK(std::string(nycdesk::StatusName(dialed)) == options.expect_status);
  if (options.expect_status == "Ok") {
    CHECK(!options.expect_version.empty());
    CHECK(version == options.expect_version);
  }
  client.Close();
  return win_test::Finish("tls_fallback_e2e");
}
