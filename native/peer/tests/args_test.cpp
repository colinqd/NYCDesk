// W2.3：peer 参数解析单测（纯逻辑，不起进程、不碰网络）。
//
// 覆盖任务书 T3.3 要求的三类反例：缺值、非法端口（0 / 65536 / 非数字）、
// 未知选项、多余位置参数；以及 --help / --listen / --connect / --both 的合法值。
// 风格与 native/win_media/tests/render_win_test.cpp 一致：CHECK 宏 + 逐条 PASS/FAIL。

#include "args.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool ok, const char* what, int line) {
  if (!ok) {
    std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
    ++g_failures;
  }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)

using nycdesk::peer::ParseArgs;
using nycdesk::peer::ParseResult;
using nycdesk::peer::ParseStatus;
using nycdesk::peer::PeerMode;

ParseResult Parse(std::vector<std::string> parts) {
  std::vector<const char*> argv;
  argv.reserve(parts.size());
  for (const std::string& part : parts) {
    argv.push_back(part.c_str());
  }
  return ParseArgs(static_cast<int>(argv.size()), argv.data());
}

void ExpectOk(const char* name, std::vector<std::string> parts, PeerMode mode, const char* address,
              std::uint16_t port) {
  const ParseResult result = Parse(std::move(parts));
  const bool ok = result.status == ParseStatus::Ok && result.options.mode == mode &&
                  result.options.address == address && result.options.port == port;
  if (!ok) {
    std::fprintf(stderr, "  %s: status=%d error='%s'\n", name, static_cast<int>(result.status),
                 result.error.c_str());
  }
  Check(ok, name, __LINE__);
  if (ok) {
    std::printf("PASS: %s\n", name);
  }
}

void ExpectError(const char* name, std::vector<std::string> parts) {
  const ParseResult result = Parse(std::move(parts));
  const bool ok = result.status == ParseStatus::Error && !result.error.empty();
  if (!ok) {
    std::fprintf(stderr, "  %s: 期望 Error 且原因非空，实际 status=%d error='%s'\n", name,
                 static_cast<int>(result.status), result.error.c_str());
  }
  Check(ok, name, __LINE__);
  if (ok) {
    std::printf("PASS: %s（%s）\n", name, result.error.c_str());
  }
}

}  // namespace

int main() {
  // --help：无论出现在哪个位置都优先返回 Help（main 退出 0）。
  {
    const ParseResult help = Parse({"nycdesk_peer", "--help"});
    CHECK(help.status == ParseStatus::Help);
    if (help.status == ParseStatus::Help) {
      std::printf("PASS: --help\n");
    }
    const ParseResult help_late = Parse({"nycdesk_peer", "--listen", "127.0.0.1:8080", "--help"});
    CHECK(help_late.status == ParseStatus::Help);
  }

  // 合法值
  ExpectOk("--listen 合法值", {"nycdesk_peer", "--listen", "127.0.0.1:24800"}, PeerMode::Listen,
           "127.0.0.1", 24800);
  ExpectOk("--connect 合法值", {"nycdesk_peer", "--connect", "10.1.2.3:65535"}, PeerMode::Connect,
           "10.1.2.3", 65535);
  ExpectOk("--both 合法值", {"nycdesk_peer", "--both", "24800"}, PeerMode::Both, "127.0.0.1", 24800);

  // 缺值
  ExpectError("--listen 缺值", {"nycdesk_peer", "--listen"});
  ExpectError("--connect 缺值", {"nycdesk_peer", "--connect"});
  ExpectError("--both 缺值", {"nycdesk_peer", "--both"});

  // 非法端口：0、65536、非数字、溢出、空、负数
  ExpectError("--both 端口 0", {"nycdesk_peer", "--both", "0"});
  ExpectError("--both 端口 65536", {"nycdesk_peer", "--both", "65536"});
  ExpectError("--both 端口非数字", {"nycdesk_peer", "--both", "abc"});
  ExpectError("--listen 端口 0", {"nycdesk_peer", "--listen", "127.0.0.1:0"});
  ExpectError("--listen 端口非数字", {"nycdesk_peer", "--listen", "127.0.0.1:8x"});
  ExpectError("--listen 端口溢出", {"nycdesk_peer", "--listen", "127.0.0.1:999999"});
  ExpectError("--connect 端口为空", {"nycdesk_peer", "--connect", "127.0.0.1:"});
  ExpectError("--connect 地址为空", {"nycdesk_peer", "--connect", ":24800"});
  ExpectError("--connect 端口负数", {"nycdesk_peer", "--connect", "127.0.0.1:-1"});

  // 未知选项 / 多余位置参数 / 缺少模式 / 重复模式
  ExpectError("未知选项", {"nycdesk_peer", "--bogus"});
  ExpectError("合法模式后的未知选项", {"nycdesk_peer", "--both", "24800", "--bogus"});
  ExpectError("多余位置参数", {"nycdesk_peer", "--both", "24800", "extra"});
  ExpectError("只有位置参数", {"nycdesk_peer", "24800"});
  ExpectError("缺少模式", {"nycdesk_peer"});
  ExpectError("重复模式", {"nycdesk_peer", "--listen", "127.0.0.1:24800", "--both", "24801"});

  if (g_failures == 0) {
    std::printf("PASS: peer_args\n");
    return 0;
  }
  std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
  return 1;
}
