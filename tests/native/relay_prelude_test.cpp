// 中继前导协议（控制面）单测：格式化 / 解析 / 拒绝原因。
//
// 为什么这段值得单测：它是中继路径上唯一的**判定点**——PAIRED 之后就是纯字节，
// 之前全是控制面。解析错一个字段的后果不是"少一个功能"，而是"会话在没有配对的情况下
// 开始在错误的流上跑"（把 ERR 当成 PAIRED 会让上层在一条被中继关掉的连接上做 TLS）。
//
// 这一层刻意不碰网络：DialRelay 的行为由三端端到端脚本覆盖（需要真进程 + 真中继），
// 而这里把"一行文本怎么解释"钉死，两层的失败原因因此不会互相混淆。

#include <string>

#include "mini_test.hpp"
#include "nycdesk/transport/relay.hpp"

namespace {

using nycdesk::transport::FormatRelayPrelude;
using nycdesk::transport::ParseRelayReply;
using nycdesk::transport::RelayEndpoint;
using nycdesk::transport::RelayReplyKind;

RelayEndpoint MakeEndpoint() {
  RelayEndpoint endpoint{};
  const char host[] = "relay.example.test";
  for (std::size_t index = 0; index < sizeof(host); ++index) {
    endpoint.host[index] = host[index];
  }
  endpoint.port = 3002;
  endpoint.token = "nrt1.payload.sig";
  endpoint.session_id = "sess-42";
  endpoint.role = "viewer";
  return endpoint;
}

void TestPreludeFormat() {
  const std::string line = FormatRelayPrelude(MakeEndpoint());
  CHECK_EQ(line, std::string("NYCDESK-RELAY/1 viewer sess-42 nrt1.payload.sig\n"));
}

// 前导行必须以换行结尾且只有 4 段：中继按空白切分，多一个字段就会整体解析失败。
void TestPreludeIsFourFields() {
  const std::string line = FormatRelayPrelude(MakeEndpoint());
  int fields = 0;
  bool in_field = false;
  for (const char c : line) {
    const bool space = c == ' ' || c == '\n';
    if (!space && !in_field) {
      ++fields;
      in_field = true;
    } else if (space && in_field) {
      in_field = false;
    }
  }
  CHECK_EQ(fields, 4);
}

void TestParseOkCarriesSession() {
  const auto reply = ParseRelayReply("OK sess-42\n");
  CHECK(reply.kind == RelayReplyKind::Ok);
  CHECK_EQ(reply.detail, std::string("sess-42"));
}

void TestParsePaired() {
  const auto reply = ParseRelayReply("PAIRED\n");
  CHECK(reply.kind == RelayReplyKind::Paired);
  // PAIRED 不带参数：多出来的内容不该被当成 session_id 之类的东西。
  CHECK_EQ(reply.detail, std::string(""));
}

void TestParseErrorKeepsReason() {
  const auto reply = ParseRelayReply("ERR replay\n");
  CHECK(reply.kind == RelayReplyKind::Error);
  CHECK_EQ(reply.detail, std::string("replay"));
}

// 未知行必须是 Unknown 而不是"顺手当成 Ok"：把看不懂的应答当成功，等于在一条
// 不知道处于什么状态的连接上继续跑会话。
void TestParseUnknownLine() {
  CHECK(ParseRelayReply("WHAT\n").kind == RelayReplyKind::Unknown);
  CHECK(ParseRelayReply("").kind == RelayReplyKind::Unknown);
  CHECK(ParseRelayReply("OKAY sess\n").kind == RelayReplyKind::Unknown);
}

// CRLF：有些中间设备/代理会重写行尾，这里必须容忍（否则 Windows 侧偶发失败）。
void TestParseToleratesCrLfAndPadding() {
  const auto reply = ParseRelayReply("  OK   sess-42  \r\n");
  CHECK(reply.kind == RelayReplyKind::Ok);
  CHECK_EQ(reply.detail, std::string("sess-42"));
}

// 票据里含点、不含空格是这套协议的硬前提（见 server/relay/README.md）。
// 一条带空格的常量检查，防止以后有人把票据格式改成含空格的编码。
void TestTokenHasNoSpaces() {
  RelayEndpoint endpoint = MakeEndpoint();
  endpoint.token = "nrt1.abc.def";
  const std::string line = FormatRelayPrelude(endpoint);
  CHECK(line.find(' ') != std::string::npos);
  // 只允许 3 个分隔空格（魔数/角色/会话/票据之间）。
  std::size_t spaces = 0;
  for (const char c : line) {
    if (c == ' ') {
      ++spaces;
    }
  }
  CHECK_EQ(spaces, 3u);
}

}  // namespace

TEST(relay_prelude_format) { TestPreludeFormat(); }
TEST(relay_prelude_four_fields) { TestPreludeIsFourFields(); }
TEST(relay_prelude_parse_ok) { TestParseOkCarriesSession(); }
TEST(relay_prelude_parse_paired) { TestParsePaired(); }
TEST(relay_prelude_parse_error) { TestParseErrorKeepsReason(); }
TEST(relay_prelude_parse_unknown) { TestParseUnknownLine(); }
TEST(relay_prelude_parse_crlf) { TestParseToleratesCrLfAndPadding(); }
TEST(relay_prelude_token_no_spaces) { TestTokenHasNoSpaces(); }
