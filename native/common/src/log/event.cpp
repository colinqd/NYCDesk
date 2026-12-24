// 统一结构化日志实现（P2-B2）。字段契约见头文件注释。

#include "nycdesk/log/event.hpp"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>

#include "nycdesk/crypto/sha2.hpp"
#include "nycdesk/json/json.hpp"

namespace nycdesk::log {
namespace {

// 敏感词根：命中即丢弃。用标识符边界匹配，避免 `keyframes` / `spinner` 误伤。
constexpr std::string_view kSensitiveRoots[] = {
    "pairing", "proof", "psk", "password", "passwd", "token",
    "secret",  "pin",   "key", "verifier", "credential",
};

std::string ToLowerAscii(std::string_view text) {
  std::string lower(text);
  for (char& ch : lower) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }
  return lower;
}

bool IsIdentifierChar(char ch) {
  return std::isalnum(static_cast<unsigned char>(ch)) != 0;
}

void AppendField(std::string* out, std::string_view key, std::string_view value) {
  if (value.empty()) {
    return;
  }
  if (!out->empty()) {
    *out += ' ';
  }
  *out += key;
  *out += '=';
  // 摘要是一行一条（`log_summary ...`）：对端可控的文本（错误文案、路径、detail）里
  // 带 \n/\r/控制字符会破坏单行格式，甚至伪造一行摘要（日志注入）。JSON 路径由
  // json::Write 正确转义，不受影响；这里把控制字符转成 \xHH（NYCD-350 F-13）。
  static constexpr char kHex[] = "0123456789abcdef";
  for (const char ch : value) {
    const unsigned char byte = static_cast<unsigned char>(ch);
    if (byte < 0x20U || byte == 0x7FU) {
      *out += "\\x";
      *out += kHex[byte >> 4];
      *out += kHex[byte & 0x0FU];
    } else {
      *out += ch;
    }
  }
}

}  // namespace

std::string NowUtcIso8601() {
  const auto now = std::chrono::system_clock::now();
  const auto seconds = std::chrono::time_point_cast<std::chrono::seconds>(now);
  const auto millis =
      std::chrono::duration_cast<std::chrono::milliseconds>(now - seconds).count();
  const std::time_t as_time = std::chrono::system_clock::to_time_t(seconds);

  std::tm utc{};
#ifdef _WIN32
  gmtime_s(&utc, &as_time);
#else
  gmtime_r(&as_time, &utc);
#endif

  // 日期时间部分交给 strftime：它按 tm 字段格式化，GCC 13 的 -Wformat-truncation 不会把
  // 「int 的完整取值区间」当成可能的输入（同一条时间戳用 %04d 逐字段拼时，32 字节缓冲区
  // 在 -Werror 下被判成可能截断，而 tm 的字段本来就跑不出那个区间）。
  char stamp[24];
  if (std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &utc) == 0) {
    return std::string();
  }
  char buffer[48];
  std::snprintf(buffer, sizeof(buffer), "%s.%03dZ", stamp, static_cast<int>(millis));
  return std::string(buffer);
}

std::string HashSessionId(std::string_view raw_session_id) {
  if (raw_session_id.empty()) {
    return std::string();
  }
  const crypto::Sha256Digest digest = crypto::Sha256(crypto::AsByteSpan(raw_session_id));
  static constexpr char kHex[] = "0123456789abcdef";
  std::string hex;
  hex.reserve(16);
  for (std::size_t i = 0; i < 8; ++i) {
    hex.push_back(kHex[digest[i] >> 4]);
    hex.push_back(kHex[digest[i] & 0x0F]);
  }
  return hex;
}

bool IsSensitiveKey(std::string_view key) noexcept {
  const std::string lower = ToLowerAscii(key);
  for (const std::string_view root : kSensitiveRoots) {
    std::size_t pos = 0;
    while ((pos = lower.find(root, pos)) != std::string::npos) {
      const bool left_ok = pos == 0 || !IsIdentifierChar(lower[pos - 1]);
      const std::size_t end = pos + root.size();
      const bool right_ok = end >= lower.size() || !IsIdentifierChar(lower[end]);
      if (left_ok && right_ok) {
        return true;
      }
      pos = end;
    }
  }
  return false;
}

Event::Event(std::string_view event) : event_(event), timestamp_(NowUtcIso8601()) {}

Event& Event::At(std::string_view iso8601) {
  timestamp_ = std::string(iso8601);
  return *this;
}

Event& Event::Role(std::string_view role) {
  role_ = std::string(role);
  return *this;
}

Event& Event::Transport(std::string_view transport) {
  transport_ = std::string(transport);
  return *this;
}

Event& Event::TlsVersion(std::string_view tls_version) {
  tls_version_ = std::string(tls_version);
  return *this;
}

Event& Event::SessionId(std::string_view raw_session_id) {
  session_id_hash_ = HashSessionId(raw_session_id);
  return *this;
}

Event& Event::ErrorCode(std::string_view error_code) {
  error_code_ = std::string(error_code);
  return *this;
}

Event& Event::CaptureLevel(std::string_view capture_level) {
  capture_level_ = std::string(capture_level);
  return *this;
}

Event& Event::Profile(std::string_view profile) {
  profile_ = std::string(profile);
  return *this;
}

Event& Event::Count(std::string_view key, std::uint64_t value) {
  if (key.empty()) {
    return *this;
  }
  if (IsSensitiveKey(key)) {
    redacted_ = true;
    return *this;
  }
  Extra extra;
  extra.key = std::string(key);
  extra.number = value;
  extra.kind = Extra::Kind::U64;
  extras_.push_back(std::move(extra));
  return *this;
}

Event& Event::Number(std::string_view key, double value) {
  if (key.empty()) {
    return *this;
  }
  if (IsSensitiveKey(key)) {
    redacted_ = true;
    return *this;
  }
  Extra extra;
  extra.key = std::string(key);
  extra.real = value;
  extra.kind = Extra::Kind::Double;
  extras_.push_back(std::move(extra));
  return *this;
}

Event& Event::Text(std::string_view key, std::string_view value) {
  if (key.empty()) {
    return *this;
  }
  if (IsSensitiveKey(key)) {
    redacted_ = true;
    return *this;
  }
  Extra extra;
  extra.key = std::string(key);
  extra.text = std::string(value);
  extras_.push_back(std::move(extra));
  return *this;
}

std::string Event::ToJson() const {
  json::Value object = json::Value::MakeObject();
  object.Set(kEventField, json::Value::MakeString(event_));
  object.Set(kTimestampField, json::Value::MakeString(timestamp_));

  const auto add_string = [&object](std::string_view key, const std::string& value) {
    if (!value.empty()) {
      object.Set(key, json::Value::MakeString(value));
    }
  };
  add_string(kRoleField, role_);
  add_string(kTransportField, transport_);
  add_string(kTlsVersionField, tls_version_);
  add_string(kSessionIdHashField, session_id_hash_);
  add_string(kErrorCodeField, error_code_);
  add_string(kCaptureLevelField, capture_level_);
  add_string(kProfileField, profile_);

  for (const Extra& extra : extras_) {
    switch (extra.kind) {
      case Extra::Kind::U64:
        object.Set(extra.key, json::Value::MakeU64(extra.number));
        break;
      case Extra::Kind::Double:
        object.Set(extra.key, json::Value::MakeDouble(extra.real));
        break;
      case Extra::Kind::Text:
        object.Set(extra.key, json::Value::MakeString(extra.text));
        break;
    }
  }
  return json::Write(object);
}

std::string Event::ToSummary() const {
  std::string summary;
  AppendField(&summary, kEventField, event_);
  AppendField(&summary, kRoleField, role_);
  AppendField(&summary, kTransportField, transport_);
  AppendField(&summary, kTlsVersionField, tls_version_);
  AppendField(&summary, kErrorCodeField, error_code_);
  AppendField(&summary, kCaptureLevelField, capture_level_);
  AppendField(&summary, kProfileField, profile_);
  for (const Extra& extra : extras_) {
    switch (extra.kind) {
      case Extra::Kind::U64:
        AppendField(&summary, extra.key, std::to_string(extra.number));
        break;
      case Extra::Kind::Double:
        AppendField(&summary, extra.key, std::to_string(extra.real));
        break;
      case Extra::Kind::Text:
        AppendField(&summary, extra.key, extra.text);
        break;
    }
  }
  return summary;
}

void EventSink::Write(const Event& event) {
  out_ << event.ToJson() << '\n';
  out_ << "log_summary " << event.ToSummary() << '\n';
  out_.flush();
}

}  // namespace nycdesk::log
