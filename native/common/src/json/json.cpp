// 最小 JSON 解析器 / 序列化器实现（RFC 8259 子集）。设计取舍见 json.hpp 头注释。

#include "nycdesk/json/json.hpp"

#include "nycdesk/common/zeroize.hpp"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace nycdesk::json {
namespace {

constexpr std::uint64_t kU64Max = std::numeric_limits<std::uint64_t>::max();
constexpr std::int64_t kI64Max = std::numeric_limits<std::int64_t>::max();
constexpr std::uint64_t kI64MinMagnitude = 9223372036854775808ULL;  // |INT64_MIN|

bool IsDigit(char c) noexcept { return c >= '0' && c <= '9'; }

bool IsHexDigit(char c) noexcept {
  return IsDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

std::uint32_t HexValue(char c) noexcept {
  if (IsDigit(c)) {
    return static_cast<std::uint32_t>(c - '0');
  }
  if (c >= 'a' && c <= 'f') {
    return static_cast<std::uint32_t>(c - 'a' + 10);
  }
  return static_cast<std::uint32_t>(c - 'A' + 10);
}

// 数字字面量的语法校验（RFC 8259 §6）：-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?
// 刻意不接受前导 '+'、前导 0（"01"）、".5"、"1."、"1e" 这些「多数解析器容忍但规范禁止」的形态。
bool IsValidNumberLexeme(std::string_view text) noexcept {
  if (text.empty()) {
    return false;
  }
  std::size_t index = 0;
  if (text[index] == '-') {
    ++index;
    if (index == text.size()) {
      return false;
    }
  }
  if (text[index] == '0') {
    ++index;
  } else if (IsDigit(text[index])) {
    while (index < text.size() && IsDigit(text[index])) {
      ++index;
    }
  } else {
    return false;
  }
  if (index < text.size() && text[index] == '.') {
    ++index;
    const std::size_t start = index;
    while (index < text.size() && IsDigit(text[index])) {
      ++index;
    }
    if (index == start) {
      return false;
    }
  }
  if (index < text.size() && (text[index] == 'e' || text[index] == 'E')) {
    ++index;
    if (index < text.size() && (text[index] == '+' || text[index] == '-')) {
      ++index;
    }
    const std::size_t start = index;
    while (index < text.size() && IsDigit(text[index])) {
      ++index;
    }
    if (index == start) {
      return false;
    }
  }
  return index == text.size();
}

// 十进制无符号解析（拒绝符号 / 小数点 / 指数 / 溢出）。
bool ParseUnsignedLexeme(std::string_view text, std::uint64_t* out) noexcept {
  if (text.empty()) {
    return false;
  }
  std::uint64_t value = 0;
  for (const char c : text) {
    if (!IsDigit(c)) {
      return false;
    }
    const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
    if (value > (kU64Max - digit) / 10U) {
      return false;  // 溢出
    }
    value = value * 10U + digit;
  }
  *out = value;
  return true;
}

// 十进制有符号解析（同上，另做 INT64_MIN 的边界处理）。
bool ParseSignedLexeme(std::string_view text, std::int64_t* out) noexcept {
  bool negative = false;
  if (!text.empty() && text.front() == '-') {
    negative = true;
    text.remove_prefix(1);
  }
  std::uint64_t magnitude = 0;
  if (!ParseUnsignedLexeme(text, &magnitude)) {
    return false;
  }
  const std::uint64_t limit = negative ? kI64MinMagnitude : static_cast<std::uint64_t>(kI64Max);
  if (magnitude > limit) {
    return false;
  }
  if (negative) {
    if (magnitude == kI64MinMagnitude) {
      *out = std::numeric_limits<std::int64_t>::min();
      return true;
    }
    *out = -static_cast<std::int64_t>(magnitude);
    return true;
  }
  *out = static_cast<std::int64_t>(magnitude);
  return true;
}

// 把码点写成 UTF-8（调用方保证 <= 0x10FFFF 且不在代理区）。
void AppendUtf8(std::string* out, std::uint32_t code_point) {
  if (code_point <= 0x7FU) {
    out->push_back(static_cast<char>(code_point));
    return;
  }
  if (code_point <= 0x7FFU) {
    out->push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
    out->push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    return;
  }
  if (code_point <= 0xFFFFU) {
    out->push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
    out->push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
    out->push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    return;
  }
  out->push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
  out->push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
  out->push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
  out->push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
}

// 递归下降解析器。所有失败都只经 SetError 归因，对外统一 InvalidArgument。
class Parser {
 public:
  Parser(std::string_view text, ParseError* error) noexcept : text_(text), error_(error) {}

  Status ParseDocument(Value* out) {
    SkipWhitespace();
    if (cursor_ >= text_.size()) {
      return Fail("empty document");
    }
    const Status status = ParseValue(out, 1);
    if (!IsOk(status)) {
      return status;
    }
    SkipWhitespace();
    if (cursor_ != text_.size()) {
      return Fail("trailing content after top-level value");
    }
    return Status::Ok;
  }

 private:
  Status Fail(const char* reason) noexcept {
    if (error_ != nullptr) {
      error_->offset = cursor_ < text_.size() ? cursor_ : (text_.empty() ? 0 : text_.size());
      error_->reason = reason;
      // 行列信息只在失败时算一次（O(n)，但失败路径不热）。
      std::size_t line = 1;
      std::size_t column = 1;
      const std::size_t limit = cursor_ < text_.size() ? cursor_ : text_.size();
      for (std::size_t index = 0; index < limit; ++index) {
        if (text_[index] == '\n') {
          ++line;
          column = 1;
        } else {
          ++column;
        }
      }
      error_->line = line;
      error_->column = column;
    }
    return Status::InvalidArgument;
  }

  void SkipWhitespace() noexcept {
    while (cursor_ < text_.size()) {
      const char c = text_[cursor_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++cursor_;
        continue;
      }
      break;
    }
  }

  bool Consume(char expected) noexcept {
    if (cursor_ < text_.size() && text_[cursor_] == expected) {
      ++cursor_;
      return true;
    }
    return false;
  }

  bool ConsumeLiteral(std::string_view literal) noexcept {
    if (text_.size() - cursor_ < literal.size()) {
      return false;
    }
    if (text_.substr(cursor_, literal.size()) != literal) {
      return false;
    }
    cursor_ += literal.size();
    return true;
  }

  Status ParseValue(Value* out, std::size_t depth) {
    if (cursor_ >= text_.size()) {
      return Fail("unexpected end of input");
    }
    const char c = text_[cursor_];
    switch (c) {
      case '{':
        return ParseObject(out, depth);
      case '[':
        return ParseArray(out, depth);
      case '"': {
        std::string content;
        const Status status = ParseString(&content);
        if (!IsOk(status)) {
          return status;
        }
        *out = Value::MakeString(content);
        return Status::Ok;
      }
      case 't':
        if (!ConsumeLiteral("true")) {
          return Fail("invalid literal (expected 'true')");
        }
        *out = Value::MakeBool(true);
        return Status::Ok;
      case 'f':
        if (!ConsumeLiteral("false")) {
          return Fail("invalid literal (expected 'false')");
        }
        *out = Value::MakeBool(false);
        return Status::Ok;
      case 'n':
        if (!ConsumeLiteral("null")) {
          return Fail("invalid literal (expected 'null')");
        }
        *out = Value::MakeNull();
        return Status::Ok;
      default:
        break;
    }
    if (c == '-' || IsDigit(c)) {
      return ParseNumber(out);
    }
    return Fail("unexpected character");
  }

  Status ParseNumber(Value* out) {
    const std::size_t start = cursor_;
    if (text_[cursor_] == '-') {
      ++cursor_;
    }
    while (cursor_ < text_.size() && IsDigit(text_[cursor_])) {
      ++cursor_;
    }
    if (cursor_ < text_.size() && text_[cursor_] == '.') {
      ++cursor_;
      while (cursor_ < text_.size() && IsDigit(text_[cursor_])) {
        ++cursor_;
      }
    }
    if (cursor_ < text_.size() && (text_[cursor_] == 'e' || text_[cursor_] == 'E')) {
      ++cursor_;
      if (cursor_ < text_.size() && (text_[cursor_] == '+' || text_[cursor_] == '-')) {
        ++cursor_;
      }
      while (cursor_ < text_.size() && IsDigit(text_[cursor_])) {
        ++cursor_;
      }
    }
    const std::string_view lexeme = text_.substr(start, cursor_ - start);
    if (!IsValidNumberLexeme(lexeme)) {
      cursor_ = start;
      return Fail("invalid number");
    }
    *out = Value::MakeNumber(lexeme);
    return Status::Ok;
  }

  // 读取 4 位十六进制（`\uXXXX` 的后四位）。
  bool ReadHex4(std::uint32_t* out) noexcept {
    if (text_.size() - cursor_ < 4) {
      return false;
    }
    std::uint32_t value = 0;
    for (std::size_t index = 0; index < 4; ++index) {
      const char c = text_[cursor_ + index];
      if (!IsHexDigit(c)) {
        return false;
      }
      value = (value << 4U) | HexValue(c);
    }
    cursor_ += 4;
    *out = value;
    return true;
  }

  Status ParseString(std::string* out) {
    // 调用方已确认当前字符是 '"'
    ++cursor_;
    out->clear();
    while (true) {
      if (cursor_ >= text_.size()) {
        return Fail("unterminated string");
      }
      const char c = text_[cursor_];
      if (c == '"') {
        ++cursor_;
        break;
      }
      if (static_cast<unsigned char>(c) < 0x20U) {
        return Fail("raw control character in string");
      }
      if (c != '\\') {
        out->push_back(c);
        ++cursor_;
      } else {
        ++cursor_;
        if (cursor_ >= text_.size()) {
          return Fail("unterminated escape");
        }
        const char escape = text_[cursor_];
        ++cursor_;
        switch (escape) {
          case '"':
            out->push_back('"');
            break;
          case '\\':
            out->push_back('\\');
            break;
          case '/':
            out->push_back('/');
            break;
          case 'b':
            out->push_back('\b');
            break;
          case 'f':
            out->push_back('\f');
            break;
          case 'n':
            out->push_back('\n');
            break;
          case 'r':
            out->push_back('\r');
            break;
          case 't':
            out->push_back('\t');
            break;
          case 'u': {
            std::uint32_t code_point = 0;
            if (!ReadHex4(&code_point)) {
              return Fail("invalid \\u escape");
            }
            if (code_point >= 0xDC00U && code_point <= 0xDFFFU) {
              return Fail("lone low surrogate in \\u escape");
            }
            if (code_point >= 0xD800U && code_point <= 0xDBFFU) {
              // 高位代理：必须紧跟一个低位代理，否则是无效 UTF-16 序列
              if (!ConsumeLiteral("\\u")) {
                return Fail("high surrogate without low surrogate");
              }
              std::uint32_t low = 0;
              if (!ReadHex4(&low)) {
                return Fail("invalid low surrogate escape");
              }
              if (low < 0xDC00U || low > 0xDFFFU) {
                return Fail("high surrogate followed by non-surrogate");
              }
              code_point = 0x10000U + ((code_point - 0xD800U) << 10U) + (low - 0xDC00U);
            }
            AppendUtf8(out, code_point);
            break;
          }
          default:
            return Fail("unknown escape character");
        }
      }
      if (out->size() > kMaxStringBytes) {
        return Fail("string too long");
      }
    }
    // 原始字节可能本身不是合法 UTF-8（转义产出的部分一定合法），整体校验一次。
    if (!IsValidUtf8(*out)) {
      return Fail("string is not valid UTF-8");
    }
    return Status::Ok;
  }

  Status ParseArray(Value* out, std::size_t depth) {
    if (depth > kMaxDepth) {
      return Fail("nesting too deep");
    }
    ++cursor_;  // '['
    Value array = Value::MakeArray();
    SkipWhitespace();
    if (Consume(']')) {
      *out = std::move(array);
      return Status::Ok;
    }
    std::size_t count = 0;
    while (true) {
      if (count >= kMaxArrayElements) {
        return Fail("array too long");
      }
      Value element;
      const Status status = ParseValue(&element, depth + 1);
      if (!IsOk(status)) {
        return status;
      }
      array.Push(std::move(element));
      ++count;
      SkipWhitespace();
      if (Consume(',')) {
        SkipWhitespace();
        continue;
      }
      if (Consume(']')) {
        break;
      }
      return Fail("expected ',' or ']' in array");
    }
    *out = std::move(array);
    return Status::Ok;
  }

  Status ParseObject(Value* out, std::size_t depth) {
    if (depth > kMaxDepth) {
      return Fail("nesting too deep");
    }
    ++cursor_;  // '{'
    Value object = Value::MakeObject();
    SkipWhitespace();
    if (Consume('}')) {
      *out = std::move(object);
      return Status::Ok;
    }
    std::size_t count = 0;
    while (true) {
      if (count >= kMaxObjectKeys) {
        return Fail("too many object keys");
      }
      SkipWhitespace();
      if (cursor_ >= text_.size() || text_[cursor_] != '"') {
        return Fail("expected object key string");
      }
      std::string key;
      const Status key_status = ParseString(&key);
      if (!IsOk(key_status)) {
        return key_status;
      }
      // 重复键直接拒收：留着会让「取第一个还是最后一个」变成实现细节，
      // 同一报文在三端出现不同语义是协议层最典型的走私面。
      if (object.Find(key) != nullptr) {
        return Fail("duplicate object key");
      }
      SkipWhitespace();
      if (!Consume(':')) {
        return Fail("expected ':' after object key");
      }
      SkipWhitespace();
      Value element;
      const Status value_status = ParseValue(&element, depth + 1);
      if (!IsOk(value_status)) {
        return value_status;
      }
      object.Set(key, std::move(element));
      ++count;
      SkipWhitespace();
      if (Consume(',')) {
        continue;
      }
      if (Consume('}')) {
        break;
      }
      return Fail("expected ',' or '}' in object");
    }
    *out = std::move(object);
    return Status::Ok;
  }

  std::string_view text_;
  std::size_t cursor_{0};
  ParseError* error_{nullptr};
};

void WriteString(std::string* out, std::string_view text) {
  out->push_back('"');
  for (const char c : text) {
    const unsigned char byte = static_cast<unsigned char>(c);
    switch (c) {
      case '"':
        out->append("\\\"");
        break;
      case '\\':
        out->append("\\\\");
        break;
      case '\b':
        out->append("\\b");
        break;
      case '\f':
        out->append("\\f");
        break;
      case '\n':
        out->append("\\n");
        break;
      case '\r':
        out->append("\\r");
        break;
      case '\t':
        out->append("\\t");
        break;
      default:
        if (byte < 0x20U) {
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned int>(byte));
          out->append(buffer);
        } else {
          out->push_back(c);  // UTF-8 原样输出
        }
        break;
    }
  }
  out->push_back('"');
}

void WriteValue(std::string* out, const Value& value) {
  switch (value.type()) {
    case Type::Null:
      out->append("null");
      return;
    case Type::Bool:
      out->append(value.BoolValue() ? "true" : "false");
      return;
    case Type::Number:
      out->append(value.NumberText());
      return;
    case Type::String: {
      std::string_view text;
      (void)value.AsString(&text);
      WriteString(out, text);
      return;
    }
    case Type::Array: {
      out->push_back('[');
      for (std::size_t index = 0; index < value.size(); ++index) {
        const Value* element = nullptr;
        if (!value.TryAt(index, &element) || element == nullptr) {
          continue;  // 不可达：size() 与容器一致
        }
        if (index != 0) {
          out->push_back(',');
        }
        WriteValue(out, *element);
      }
      out->push_back(']');
      return;
    }
    case Type::Object: {
      out->push_back('{');
      for (std::size_t index = 0; index < value.size(); ++index) {
        std::string_view key;
        const Value* element = nullptr;
        if (!value.TryEntry(index, &key, &element) || element == nullptr) {
          continue;
        }
        if (index != 0) {
          out->push_back(',');
        }
        WriteString(out, key);
        out->push_back(':');
        WriteValue(out, *element);
      }
      out->push_back('}');
      return;
    }
  }
}

constexpr char kBase64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int Base64Index(char c) noexcept {
  for (int index = 0; index < 64; ++index) {
    if (kBase64Alphabet[index] == c) {
      return index;
    }
  }
  return -1;
}

}  // namespace

// ---------------------------------------------------------------------------
// Value
// ---------------------------------------------------------------------------

Value Value::MakeBool(bool value) {
  Value out;
  out.type_ = Type::Bool;
  out.bool_ = value;
  return out;
}

Value Value::MakeNumber(std::string_view lexeme) {
  Value out;
  out.type_ = Type::Number;
  out.text_.assign(lexeme);
  return out;
}

Value Value::MakeU64(std::uint64_t value) {
  Value out;
  out.type_ = Type::Number;
  out.text_ = std::to_string(value);
  return out;
}

Value Value::MakeI64(std::int64_t value) {
  Value out;
  out.type_ = Type::Number;
  out.text_ = std::to_string(value);
  return out;
}

Value Value::MakeDouble(double value) {
  Value out;
  out.type_ = Type::Number;
  char buffer[40];
  // %.17g 能无损往返 double；依赖 C locale（本工程不调用 setlocale）。
  std::snprintf(buffer, sizeof(buffer), "%.17g", value);
  out.text_.assign(buffer);
  return out;
}

Value Value::MakeString(std::string_view value) {
  Value out;
  out.type_ = Type::String;
  out.text_.assign(value);
  return out;
}

Value Value::MakeArray() {
  Value out;
  out.type_ = Type::Array;
  return out;
}

Value Value::MakeObject() {
  Value out;
  out.type_ = Type::Object;
  return out;
}

bool Value::AsBool(bool* out) const noexcept {
  if (type_ != Type::Bool || out == nullptr) {
    return false;
  }
  *out = bool_;
  return true;
}

bool Value::AsU64(std::uint64_t* out) const noexcept {
  if (type_ != Type::Number || out == nullptr) {
    return false;
  }
  return ParseUnsignedLexeme(text_, out);
}

bool Value::AsI64(std::int64_t* out) const noexcept {
  if (type_ != Type::Number || out == nullptr) {
    return false;
  }
  return ParseSignedLexeme(text_, out);
}

bool Value::AsU8(std::uint8_t* out) const noexcept {
  std::uint64_t value = 0;
  if (!AsU64(&value) || value > 0xFFU) {
    return false;
  }
  *out = static_cast<std::uint8_t>(value);
  return true;
}

bool Value::AsU16(std::uint16_t* out) const noexcept {
  std::uint64_t value = 0;
  if (!AsU64(&value) || value > 0xFFFFU) {
    return false;
  }
  *out = static_cast<std::uint16_t>(value);
  return true;
}

bool Value::AsU32(std::uint32_t* out) const noexcept {
  std::uint64_t value = 0;
  if (!AsU64(&value) || value > 0xFFFFFFFFULL) {
    return false;
  }
  *out = static_cast<std::uint32_t>(value);
  return true;
}

bool Value::AsI16(std::int16_t* out) const noexcept {
  std::int64_t value = 0;
  if (!AsI64(&value) || value < -32768 || value > 32767) {
    return false;
  }
  *out = static_cast<std::int16_t>(value);
  return true;
}

bool Value::AsI32(std::int32_t* out) const noexcept {
  std::int64_t value = 0;
  if (!AsI64(&value) || value < -2147483648LL || value > 2147483647LL) {
    return false;
  }
  *out = static_cast<std::int32_t>(value);
  return true;
}

bool Value::AsDouble(double* out) const noexcept {
  if (type_ != Type::Number || out == nullptr) {
    return false;
  }
  errno = 0;
  char* end = nullptr;
  const double value = std::strtod(text_.c_str(), &end);
  if (end != text_.c_str() + text_.size()) {
    return false;
  }
  if (!std::isfinite(value)) {
    return false;  // 1e999 / -1e999 这类「文本合法但语义溢出」
  }
  *out = value;
  return true;
}

bool Value::AsString(std::string_view* out) const noexcept {
  if (type_ != Type::String || out == nullptr) {
    return false;
  }
  *out = std::string_view(text_);
  return true;
}

std::size_t Value::size() const noexcept {
  if (type_ == Type::Array) {
    return array_.size();
  }
  if (type_ == Type::Object) {
    return object_.size();
  }
  return 0;
}

const Value* Value::Find(std::string_view key) const noexcept {
  if (type_ != Type::Object) {
    return nullptr;
  }
  for (const auto& entry : object_) {
    if (entry.first == key) {
      return &entry.second;
    }
  }
  return nullptr;
}

bool Value::TryAt(std::size_t index, const Value** out) const noexcept {
  if (type_ != Type::Array || out == nullptr || index >= array_.size()) {
    return false;
  }
  *out = &array_[index];
  return true;
}

bool Value::TryEntry(std::size_t index, std::string_view* key, const Value** out) const noexcept {
  if (type_ != Type::Object || key == nullptr || out == nullptr || index >= object_.size()) {
    return false;
  }
  *key = std::string_view(object_[index].first);
  *out = &object_[index].second;
  return true;
}

void Value::Set(std::string_view key, Value value) {
  if (type_ != Type::Object) {
    return;
  }
  for (auto& entry : object_) {
    if (entry.first == key) {
      entry.second = std::move(value);
      return;
    }
  }
  object_.emplace_back(std::string(key), std::move(value));
}

void Value::Push(Value value) {
  if (type_ != Type::Array) {
    return;
  }
  array_.push_back(std::move(value));
}

// ---------------------------------------------------------------------------
// 对外函数
// ---------------------------------------------------------------------------

Status Parse(std::string_view text, Value* out, ParseError* error) {
  if (error != nullptr) {
    *error = ParseError{};
  }
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (text.size() > kMaxInputBytes) {
    if (error != nullptr) {
      error->reason = "message larger than kMaxInputBytes";
    }
    return Status::InvalidArgument;
  }
  Parser parser(text, error);
  Status status = parser.ParseDocument(out);
  if (!IsOk(status)) {
    *out = Value();  // 失败时不留半成品
  }
  return status;
}

std::string Write(const Value& value) {
  std::string out;
  WriteValue(&out, value);
  return out;
}

std::string Base64Encode(ByteSpan bytes) {
  std::string out;
  if (IsEmpty(bytes)) {
    return out;
  }
  out.reserve(((bytes.size + 2) / 3) * 4);
  std::size_t index = 0;
  while (index + 3 <= bytes.size) {
    const std::uint32_t triple = (static_cast<std::uint32_t>(bytes.data[index]) << 16U) |
                                 (static_cast<std::uint32_t>(bytes.data[index + 1]) << 8U) |
                                 static_cast<std::uint32_t>(bytes.data[index + 2]);
    out.push_back(kBase64Alphabet[(triple >> 18U) & 0x3FU]);
    out.push_back(kBase64Alphabet[(triple >> 12U) & 0x3FU]);
    out.push_back(kBase64Alphabet[(triple >> 6U) & 0x3FU]);
    out.push_back(kBase64Alphabet[triple & 0x3FU]);
    index += 3;
  }
  const std::size_t remaining = bytes.size - index;
  if (remaining == 1) {
    const std::uint32_t value = static_cast<std::uint32_t>(bytes.data[index]) << 16U;
    out.push_back(kBase64Alphabet[(value >> 18U) & 0x3FU]);
    out.push_back(kBase64Alphabet[(value >> 12U) & 0x3FU]);
    out.append("==");
  } else if (remaining == 2) {
    const std::uint32_t value = (static_cast<std::uint32_t>(bytes.data[index]) << 16U) |
                                (static_cast<std::uint32_t>(bytes.data[index + 1]) << 8U);
    out.push_back(kBase64Alphabet[(value >> 18U) & 0x3FU]);
    out.push_back(kBase64Alphabet[(value >> 12U) & 0x3FU]);
    out.push_back(kBase64Alphabet[(value >> 6U) & 0x3FU]);
    out.push_back('=');
  }
  return out;
}

bool Base64Decode(std::string_view text, std::vector<std::uint8_t>* out) {
  if (out == nullptr) {
    return false;
  }
  if (text.empty()) {
    out->clear();
    return true;
  }
  if (text.size() % 4 != 0) {
    return false;
  }
  std::vector<std::uint8_t> buffer;
  buffer.reserve((text.size() / 4) * 3);
  for (std::size_t index = 0; index < text.size(); index += 4) {
    const bool last_quartet = (index + 4 == text.size());
    int values[4] = {0, 0, 0, 0};
    int padding = 0;
    for (int offset = 0; offset < 4; ++offset) {
      const char c = text[index + static_cast<std::size_t>(offset)];
      if (c == '=') {
        // 填充只允许出现在最后一个四元组，且只允许末尾连续 1~2 个
        if (!last_quartet || offset < 2) {
          return false;
        }
        ++padding;
        values[offset] = 0;
        continue;
      }
      if (padding != 0) {
        return false;  // '=' 之后又出现数据字符
      }
      const int value = Base64Index(c);
      if (value < 0) {
        return false;
      }
      values[offset] = value;
    }
    const std::uint32_t triple = (static_cast<std::uint32_t>(values[0]) << 18U) |
                                 (static_cast<std::uint32_t>(values[1]) << 12U) |
                                 (static_cast<std::uint32_t>(values[2]) << 6U) |
                                 static_cast<std::uint32_t>(values[3]);
    buffer.push_back(static_cast<std::uint8_t>((triple >> 16U) & 0xFFU));
    if (padding < 2) {
      buffer.push_back(static_cast<std::uint8_t>((triple >> 8U) & 0xFFU));
    }
    if (padding < 1) {
      buffer.push_back(static_cast<std::uint8_t>(triple & 0xFFU));
    }
    // 规范编码要求「填充位必须为 0」（RFC 4648 §3.5）：
    //   1 个 '=' → 只剩 2 个填充位（v2 & 0x03），不检查就能让 "AB==" 与 "AA==" 解出同一个字节，
    //   于是 base64 不再是双射，签名/指纹类用法会被绕过。
    if (padding == 2 && (triple & 0xFFFFU) != 0U) {
      return false;
    }
    if (padding == 1 && (triple & 0xFFU) != 0U) {
      return false;
    }
  }
  *out = std::move(buffer);
  return true;
}

bool IsValidUtf8(std::string_view text) noexcept {
  std::size_t index = 0;
  while (index < text.size()) {
    const unsigned char byte = static_cast<unsigned char>(text[index]);
    if (byte < 0x80U) {
      ++index;
      continue;
    }
    std::size_t extra = 0;
    std::uint32_t code_point = 0;
    if ((byte & 0xE0U) == 0xC0U) {
      extra = 1;
      code_point = byte & 0x1FU;
    } else if ((byte & 0xF0U) == 0xE0U) {
      extra = 2;
      code_point = byte & 0x0FU;
    } else if ((byte & 0xF8U) == 0xF0U) {
      extra = 3;
      code_point = byte & 0x07U;
    } else {
      return false;  // 0x80..0xBF 作为首字节 / 0xF8 以上
    }
    if (text.size() - index - 1 < extra) {
      return false;
    }
    for (std::size_t offset = 1; offset <= extra; ++offset) {
      const unsigned char continuation = static_cast<unsigned char>(text[index + offset]);
      if ((continuation & 0xC0U) != 0x80U) {
        return false;
      }
      code_point = (code_point << 6U) | (continuation & 0x3FU);
    }
    // 超长编码
    const std::uint32_t minimum = extra == 1 ? 0x80U : (extra == 2 ? 0x800U : 0x10000U);
    if (code_point < minimum) {
      return false;
    }
    if (code_point > 0x10FFFFU) {
      return false;
    }
    if (code_point >= 0xD800U && code_point <= 0xDFFFU) {
      return false;  // UTF-8 不得编码代理区
    }
    index += extra + 1;
  }
  return true;
}

void Value::WipeString() noexcept {
  if (type_ != Type::String || text_.empty()) {
    return;
  }
  nycdesk::SecureZero(text_.data(), text_.size());
  text_.clear();
  text_.shrink_to_fit();
}

}  // namespace nycdesk::json
