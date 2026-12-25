// 统一结构化日志（P2-B2）。
//
// 机器接口 = 单行 JSON，字段名见下方 k*Field（固定顺序、可缺省）；
// 人读摘要 = `log_summary event=... role=...` 一行，供人扫日志与旧脚本兼容。
//
// 为什么把「禁止字段」做进 API，而不是靠调用方自律：
//   * 会话标识只接受原文，模块内部立刻 SHA-256 摘要（session_id_hash），
//     原文既不进 JSON 也不进摘要行 —— 调用方没有「顺手打印原文」的机会；
//   * 附加字段若命中敏感词根（pairing / proof / session key / pin / password / verifier …）
//     会被丢弃并置 redacted()，而不是原样带出去；
//   * 固定字段里根本没有 pair code / SRP proof / session key / pin / password / verifier
//     的位置，想泄漏只能绕开本模块直接 printf —— 那属于日志门禁（secret_leak_check）的职责。
//
// 约束：只用标准库 + 本仓库已有的 json/crypto 原语，不引第三方。

#ifndef NYCDESK_LOG_EVENT_HPP_
#define NYCDESK_LOG_EVENT_HPP_

#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nycdesk::log {

// 机器接口的固定字段名（顺序即 ToJson 的输出顺序）。
inline constexpr std::string_view kEventField = "event";
inline constexpr std::string_view kTimestampField = "timestamp";
inline constexpr std::string_view kRoleField = "role";
inline constexpr std::string_view kTransportField = "transport";
inline constexpr std::string_view kTlsVersionField = "tls_version";
inline constexpr std::string_view kSessionIdHashField = "session_id_hash";
inline constexpr std::string_view kErrorCodeField = "error_code";
inline constexpr std::string_view kCaptureLevelField = "capture_level";
inline constexpr std::string_view kProfileField = "profile";

// UTC ISO-8601，毫秒精度，例如 `2026-11-24T10:20:30.123Z`。
std::string NowUtcIso8601();

// 会话标识摘要：SHA-256(raw) 的前 16 个十六进制字符；空输入返回空串。
std::string HashSessionId(std::string_view raw_session_id);

// 字段名是否命中敏感词根（区分标识符边界，`keyframes` 不算 `key`）。
// 门禁与运行期共用同一份语义，避免「测试通过但实现漏掉」。
bool IsSensitiveKey(std::string_view key) noexcept;

class Event {
 public:
  explicit Event(std::string_view event);

  // 测试辅助：仅 tests/native/log_event_test.cpp 使用（固定时间戳断言）；生产路径用构造时的当前时间。
  Event& At(std::string_view iso8601);
  Event& Role(std::string_view role);
  Event& Transport(std::string_view transport);
  Event& TlsVersion(std::string_view tls_version);
  // 只接受原文，内部只保存摘要；原文不会出现在 ToJson/ToSummary 的输出里。
  Event& SessionId(std::string_view raw_session_id);
  Event& ErrorCode(std::string_view error_code);
  Event& CaptureLevel(std::string_view capture_level);
  // 测试辅助：仅 tests/native/log_event_test.cpp 使用；生产路径不写 profile 字段。
  Event& Profile(std::string_view profile);

  // 附加字段：数值进 JSON number，文本进 JSON string。
  // key 命中 IsSensitiveKey → 丢弃该字段并置 redacted()。
  Event& Count(std::string_view key, std::uint64_t value);
  Event& Number(std::string_view key, double value);
  Event& Text(std::string_view key, std::string_view value);

  // 测试辅助：仅 tests/native/log_event_test.cpp 使用；生产路径只通过 ToJson/ToSummary 输出。
  bool redacted() const noexcept { return redacted_; }

  // 单行 JSON：固定字段（空值省略）→ 附加字段（插入顺序）。
  std::string ToJson() const;
  // 人读摘要：`event=... role=... <附加字段>`，绝不含会话原文。
  std::string ToSummary() const;

 private:
  struct Extra {
    enum class Kind { Text, U64, Double };
    std::string key;
    std::string text;  // Kind::Text
    std::uint64_t number{0};
    double real{0.0};
    Kind kind{Kind::Text};
  };

  std::string event_;
  std::string timestamp_;
  std::string role_;
  std::string transport_;
  std::string tls_version_;
  std::string session_id_hash_;
  std::string error_code_;
  std::string capture_level_;
  std::string profile_;
  std::vector<Extra> extras_;
  bool redacted_{false};
};

// 输出端：每个事件两行（JSON + 摘要），写完立即 flush。
class EventSink {
 public:
  explicit EventSink(std::ostream& out) : out_(out) {}

  void Write(const Event& event);

 private:
  std::ostream& out_;
};

}  // namespace nycdesk::log

#endif  // NYCDESK_LOG_EVENT_HPP_
