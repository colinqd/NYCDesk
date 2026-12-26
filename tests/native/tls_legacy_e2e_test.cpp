// 测试专用：在 Win11 上强制走 1.2-legacy，对本地信令服务做一次真实握手 + register + lookup。
//
// 为什么用链接期覆盖而不是产品开关：产品代码里不能留「强制 1.2」的开关（默认关闭的坏路径
// 仍然存在）。本文件定义 CurrentWindowsBuildNumber() 返回 19045（Win10 22H2），静态库里的
// windows_version.cpp.obj 因此不会被拉入；tls_schannel.cpp 走的仍是产品同一条决策与握手
// 代码（ShouldUseLegacyTls12ForBuild(19045) → AcquireLegacyCredential）。
//
// 用法：
//   tls_legacy_e2e_test --host 127.0.0.1 --port <port> --pin <issuer CA pin> --code 123456
//   tls_legacy_e2e_test --host 127.0.0.1 --port <port> --pin <pin> --expect-dial-fail
// 退出码：0 = 断言成立；1 = 断言失败；2 = 参数错误。

#include <cstdint>
#include <cstdio>
#include <string>

#include "nycdesk/protocol_gen.hpp"
#include "nycdesk/signaling/signaling_client.hpp"
#include "tls_e2e_support.hpp"
#include "windows_version.hpp"
#include "win_test_support.hpp"

namespace nycdesk {
namespace transport {
namespace tls_detail {

// 测试专用覆盖：让产品决策函数认为本机是 Win10 22H2。
std::uint32_t CurrentWindowsBuildNumber() { return 19045; }

}  // namespace tls_detail
}  // namespace transport
}  // namespace nycdesk

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  nycdesk_test::Options options;
  if (!nycdesk_test::ParseOptions(argc, argv, &options)) {
    std::fprintf(stderr,
                 "用法：tls_legacy_e2e_test --host <addr> --port <port> --pin <64hex> "
                 "[--code <code>] [--expect-dial-fail]\n");
    return 2;
  }

  nycdesk::signaling::Client client;
  const nycdesk::Status dialed = nycdesk_test::DialAndPrint(options, &client);
  if (options.expect_dial_fail) {
    CHECK(!nycdesk::IsOk(dialed));
    CHECK(client.tls_version().empty());
    client.Close();
    return win_test::Finish("tls_legacy_e2e");
  }
  CHECK(nycdesk::IsOk(dialed));
  CHECK(client.tls_version() == "1.2-legacy");
  if (!nycdesk::IsOk(dialed)) {
    client.Close();
    return win_test::Finish("tls_legacy_e2e");
  }

  nycdesk::protocol::SignalingRegister reg{};
  reg.device_id = "nycd-427-legacy-e2e";
  reg.pub_key = {0xAA, 0xBB};
  reg.pair_code = options.code;
  nycdesk::protocol::SignalingRegisterReply reg_reply{};
  const nycdesk::Status registered = client.Register(reg, &reg_reply);
  std::printf("register_status=%s device_id=%s error_code=%s\n", nycdesk::StatusName(registered),
              reg_reply.device_id.c_str(), client.last_error().code.c_str());
  CHECK(nycdesk::IsOk(registered));
  CHECK(reg_reply.device_id == reg.device_id);

  nycdesk::protocol::SignalingLookup lookup{};
  lookup.code = options.code;
  nycdesk::protocol::SignalingLookupReply lookup_reply{};
  const nycdesk::Status looked_up = client.Lookup(lookup, &lookup_reply);
  std::printf("lookup_status=%s lookup_device_id=%s error_code=%s\n", nycdesk::StatusName(looked_up),
              lookup_reply.device.device_id.c_str(), client.last_error().code.c_str());
  CHECK(nycdesk::IsOk(looked_up));
  CHECK(lookup_reply.device.device_id == reg.device_id);

  client.Close();
  return win_test::Finish("tls_legacy_e2e");
}
