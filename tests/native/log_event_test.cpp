// 结构化日志（P2-B2）单测：先钉死「敏感字段进不去」，再验字段契约与人读摘要。
#include <cctype>
#include <sstream>
#include <string>
#include <string_view>

#include "mini_test.hpp"
#include "nycdesk/json/json.hpp"
#include "nycdesk/log/event.hpp"

namespace {

using nycdesk::log::Event;
using nycdesk::log::EventSink;
using nycdesk::log::HashSessionId;
using nycdesk::log::IsSensitiveKey;

std::string JsonField(const std::string& json_text, std::string_view key) {
  nycdesk::json::Value parsed;
  if (nycdesk::json::Parse(json_text, &parsed) != nycdesk::Status::Ok) {
    return std::string();
  }
  const nycdesk::json::Value* value = parsed.Find(key);
  if (value == nullptr) {
    return std::string();
  }
  std::string_view text;
  if (!value->AsString(&text)) {
    return std::string();
  }
  return std::string(text);
}

}  // namespace

TEST(log_event_fixed_fields_roundtrip) {
  Event event("session.start");
  event.At("2026-11-24T10:20:30.123Z")
      .Role("host")
      .Transport("tls")
      .TlsVersion("TLS1.3")
      .ErrorCode("NONE")
      .CaptureLevel("wgc")
      .Profile("office")
      .Count("frames", 60)
      .Number("fps", 59.5);

  const std::string line = event.ToJson();
  CHECK_EQ(JsonField(line, "event"), std::string("session.start"));
  CHECK_EQ(JsonField(line, "timestamp"), std::string("2026-11-24T10:20:30.123Z"));
  CHECK_EQ(JsonField(line, "role"), std::string("host"));
  CHECK_EQ(JsonField(line, "transport"), std::string("tls"));
  CHECK_EQ(JsonField(line, "tls_version"), std::string("TLS1.3"));
  CHECK_EQ(JsonField(line, "error_code"), std::string("NONE"));
  CHECK_EQ(JsonField(line, "capture_level"), std::string("wgc"));
  CHECK_EQ(JsonField(line, "profile"), std::string("office"));
  CHECK(line.find("\"frames\":60") != std::string::npos);
  CHECK(line.find("\"fps\":59.5") != std::string::npos);
  CHECK(line.find('\n') == std::string::npos);  // 机器接口必须是单行
}

TEST(log_event_omits_empty_optional_fields) {
  Event event("session.done");
  const std::string line = event.ToJson();
  CHECK(line.find("\"role\"") == std::string::npos);
  CHECK(line.find("\"tls_version\"") == std::string::npos);
  CHECK(line.find("\"session_id_hash\"") == std::string::npos);
  CHECK(line.find("\"event\":\"session.done\"") != std::string::npos);
}

TEST(log_event_timestamp_is_utc_iso8601) {
  const std::string now = nycdesk::log::NowUtcIso8601();
  CHECK_EQ(now.size(), std::size_t{24});
  CHECK_EQ(now[4], '-');
  CHECK_EQ(now[7], '-');
  CHECK_EQ(now[10], 'T');
  CHECK_EQ(now[13], ':');
  CHECK_EQ(now[16], ':');
  CHECK_EQ(now[19], '.');
  CHECK_EQ(now.back(), 'Z');
}

TEST(log_event_session_id_is_hashed_only) {
  const std::string raw = "raw-session-value-42";
  Event event("session.start");
  event.SessionId(raw).Role("client");

  const std::string line = event.ToJson();
  const std::string summary = event.ToSummary();
  CHECK(line.find(raw) == std::string::npos);
  CHECK(summary.find(raw) == std::string::npos);

  const std::string hashed = JsonField(line, "session_id_hash");
  CHECK_EQ(hashed.size(), std::size_t{16});
  CHECK_EQ(hashed, HashSessionId(raw));
  CHECK_NE(hashed, HashSessionId("another-session"));
  for (const char ch : hashed) {
    CHECK(std::isxdigit(static_cast<unsigned char>(ch)) != 0);
  }
  CHECK_EQ(HashSessionId(""), std::string());
}

TEST(log_event_sensitive_extras_are_dropped) {
  Event event("pairing.attempt");
  event.Text("pairing_code", "123456")
      .Text("srp_proof", "deadbeef")
      .Text("session_key", "aabbccdd")
      .Text("pin", "4321")
      .Text("password", "hunter2")
      .Text("verifier", "cafebabe")
      .Text("device_name", "office-pc")
      .Count("frames", 60);

  const std::string line = event.ToJson();
  CHECK(event.redacted());
  CHECK(line.find("123456") == std::string::npos);
  CHECK(line.find("deadbeef") == std::string::npos);
  CHECK(line.find("aabbccdd") == std::string::npos);
  CHECK(line.find("4321") == std::string::npos);
  CHECK(line.find("hunter2") == std::string::npos);
  CHECK(line.find("cafebabe") == std::string::npos);
  CHECK(line.find("pairing_code") == std::string::npos);
  CHECK(line.find("session_key") == std::string::npos);
  // 非敏感字段必须保留，否则「一律丢弃」会让日志失去意义。
  CHECK_EQ(JsonField(line, "device_name"), std::string("office-pc"));
  CHECK(line.find("\"frames\":60") != std::string::npos);
}

TEST(log_event_sensitive_key_boundaries) {
  CHECK(IsSensitiveKey("pin"));
  CHECK(IsSensitiveKey("pairing_code"));
  CHECK(IsSensitiveKey("session_key"));
  CHECK(IsSensitiveKey("SRP_PROOF"));
  CHECK(IsSensitiveKey("user_password"));
  CHECK(!IsSensitiveKey("keyframes"));  // `key` 后接标识符字符 → 不命中
  CHECK(!IsSensitiveKey("spinner"));
  CHECK(!IsSensitiveKey("session_id"));
  CHECK(!IsSensitiveKey("frames"));
}

TEST(log_event_summary_is_human_readable) {
  Event event("video.rx");
  event.Role("client").Transport("tls").Count("fps", 60).Count("dropped", 0);
  const std::string summary = event.ToSummary();
  CHECK(summary.find("event=video.rx") != std::string::npos);
  CHECK(summary.find("role=client") != std::string::npos);
  CHECK(summary.find("fps=60") != std::string::npos);
  CHECK(summary.find("dropped=0") != std::string::npos);
}

// NYCD-350 F-13：摘要是一行一条，对端可控文本里的换行/控制字符必须转义，不能破坏
// 单行格式或伪造一行摘要；JSON 路径保持原样（由 json::Write 转义）。
TEST(log_event_summary_escapes_control_characters) {
  Event event("session.error");
  event.Text("detail", "a\nb\rc\td\x01");
  const std::string summary = event.ToSummary();
  CHECK(summary.find('\n') == std::string::npos);
  CHECK(summary.find('\r') == std::string::npos);
  CHECK(summary.find("detail=a\\x0ab\\x0dc\\x09d\\x01") != std::string::npos);

  const std::string json = event.ToJson();
  CHECK(json.find("\\n") != std::string::npos);
  CHECK(json.find("\\u0001") != std::string::npos);

  std::ostringstream out;
  EventSink sink(out);
  sink.Write(event);
  const std::string text = out.str();
  const std::size_t first_newline = text.find('\n');
  CHECK(first_newline != std::string::npos);
  // 恰好两行：JSON 行 + 摘要行（注入的换行没有多出一行）。
  CHECK_EQ(text.size() - 1, text.rfind('\n'));
  CHECK_EQ(text.find('\n', first_newline + 1), text.size() - 1);
}

TEST(log_event_sink_writes_json_then_summary) {
  std::ostringstream out;
  EventSink sink(out);
  Event event("session.start");
  event.Role("host");
  sink.Write(event);

  const std::string text = out.str();
  const std::size_t first_newline = text.find('\n');
  CHECK(first_newline != std::string::npos);
  CHECK(text.find("{\"event\":\"session.start\"") == 0);
  CHECK(text.find("log_summary event=session.start role=host") != std::string::npos);
  // 恰好两行：JSON 行 + 摘要行。
  CHECK_EQ(text.size() - 1, text.rfind('\n'));
  CHECK_EQ(text.find('\n', first_newline + 1), text.size() - 1);
}
