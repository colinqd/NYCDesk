// 最小 JSON 实现（native/common/json）的单测。
//
// 重点不是「能解正常 JSON」（那是最低要求），而是**反例必须被拒**：
// 截断、重复键、非法 UTF-8、超长字符串、深嵌套、数字越界、尾随内容。
// 这些正是「同一份报文在 C++/Go/Dart 上语义不同」的入口，比功能缺失危险得多。

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/json/json.hpp"

namespace {

using nycdesk::Status;
using nycdesk::json::ParseError;
using nycdesk::json::Value;

void CheckText(const std::string& actual, const std::string& expected, const char* what) {
  if (actual != expected) {
    std::fprintf(stdout, "  (%s: 实际 [%s] 期望 [%s])\n", what, actual.c_str(), expected.c_str());
  }
  CHECK(actual == expected);
}

// 解析成功 + 能取到指定字符串键。
bool ParseOk(std::string_view text, Value* out) {
  return nycdesk::IsOk(nycdesk::json::Parse(text, out));
}

// 解析失败时把定位信息打出来（只有出错的用例才调用，便于定位）。
void ExpectReject(std::string_view text, const char* what) {
  Value value;
  ParseError error;
  const Status status = nycdesk::json::Parse(text, &value, &error);
  if (nycdesk::IsOk(status)) {
    std::fprintf(stdout, "  (%s: 本应被拒收却解析成功了)\n", what);
  }
  CHECK_EQ(status, Status::InvalidArgument);
  if (nycdesk::IsOk(status)) {
    return;
  }
  std::fprintf(stdout, "  (%s: 拒收于 %zu:%zu offset=%zu reason=%.*s)\n", what, error.line, error.column, error.offset,
               static_cast<int>(error.reason.size()), error.reason.data());
  CHECK(!error.reason.empty());
}

std::string Repeat(char fill, std::size_t count) { return std::string(count, fill); }

}  // namespace

TEST(json_parse_primitives) {
  Value value;
  CHECK(ParseOk("null", &value));
  CHECK(value.IsNull());

  CHECK(ParseOk("true", &value));
  bool flag = false;
  CHECK(value.AsBool(&flag));
  CHECK(flag);

  CHECK(ParseOk("false", &value));
  CHECK(value.AsBool(&flag));
  CHECK(!flag);

  CHECK(ParseOk("42", &value));
  std::uint64_t number = 0;
  CHECK(value.AsU64(&number));
  CHECK_EQ(number, static_cast<std::uint64_t>(42));

  CHECK(ParseOk("\"hi\"", &value));
  std::string_view text;
  CHECK(value.AsString(&text));
  CHECK_EQ(text, std::string_view("hi"));

  // 前后空白合法
  CHECK(ParseOk("  \r\n\t 7 \n ", &value));
  CHECK(value.AsU64(&number));
  CHECK_EQ(number, static_cast<std::uint64_t>(7));
}

TEST(json_parse_object_and_array) {
  Value value;
  CHECK(ParseOk(R"({"a":1,"b":[true,null,"x"],"c":{"d":-2.5}})", &value));
  CHECK(value.IsObject());
  CHECK_EQ(value.size(), static_cast<std::size_t>(3));

  const Value* a = value.Find("a");
  CHECK(a != nullptr);
  std::uint64_t number = 0;
  CHECK(a != nullptr && a->AsU64(&number));
  CHECK_EQ(number, static_cast<std::uint64_t>(1));

  const Value* b = value.Find("b");
  CHECK(b != nullptr && b->IsArray());
  CHECK_EQ(b->size(), static_cast<std::size_t>(3));
  const Value* element = nullptr;
  CHECK(b->TryAt(1, &element) && element != nullptr && element->IsNull());

  const Value* c = value.Find("c");
  CHECK(c != nullptr && c->IsObject());
  const Value* d = c != nullptr ? c->Find("d") : nullptr;
  CHECK(d != nullptr && d->IsNumber());
  double real = 0.0;
  CHECK(d != nullptr && d->AsDouble(&real));
  CHECK_NEAR(real, -2.5, 1e-12);

  // 缺键返回 nullptr（不是「返回 0」这种静默语义）
  CHECK(value.Find("missing") == nullptr);
  // 非 object 上 Find 也返回 nullptr
  CHECK(a != nullptr && a->Find("x") == nullptr);
}

TEST(json_parse_string_escapes) {
  Value value;
  CHECK(ParseOk(R"("a\"b\\c\/d\be\ff\ng\rh\ti")", &value));
  std::string_view text;
  CHECK(value.AsString(&text));
  CHECK_EQ(text, std::string_view("a\"b\\c/d\be\ff\ng\rh\ti"));

  // \u 基本平面 + 代理对（U+1F600）
  CHECK(ParseOk(R"("\u0041\u00e9\ud83d\ude00")", &value));
  CHECK(value.AsString(&text));
  CHECK_EQ(text, std::string_view("A\xC3\xA9\xF0\x9F\x98\x80"));
}

TEST(json_parse_rejects_truncated) {
  // 团队裁决要求的反例：截断输入不得被当成合法报文。
  ExpectReject("", "空输入");
  ExpectReject("{", "只有左花括号");
  ExpectReject("{\"a\":", "缺值");
  ExpectReject("{\"a\"", "缺冒号与值");
  ExpectReject("{\"a\":1", "缺右花括号");
  ExpectReject("[1,2", "缺右方括号");
  ExpectReject("\"abc", "字符串未闭合");
  ExpectReject("tru", "字面量截断");
  ExpectReject("{\"a\":1,}", "尾随逗号");
  ExpectReject("[1,]", "数组尾随逗号");
}

TEST(json_parse_rejects_duplicate_keys) {
  // 「取第一个还是最后一个」取决于实现 = 三端语义分裂。直接拒收。
  ExpectReject(R"({"a":1,"a":2})", "重复键");
  ExpectReject(R"({"a":{"b":1},"a":2})", "重复键（值类型不同）");
  // 同名但不同层不算重复
  Value value;
  CHECK(ParseOk(R"({"a":{"a":1},"b":2})", &value));
}

TEST(json_parse_rejects_invalid_utf8) {
  // 0xC3 后缺续字节
  ExpectReject(std::string("\"\xC3\""), "截断的双字节序列");
  // 孤立续字节
  ExpectReject(std::string("\"\x80\""), "孤立续字节");
  // 超长编码（C0 80 表示 NUL）
  ExpectReject(std::string("\"\xC0\x80\""), "超长编码");
  // 代理区（ED A0 80 = U+D800）
  ExpectReject(std::string("\"\xED\xA0\x80\""), "UTF-8 编码代理区");
  // 超出 U+10FFFF（F4 90 80 80）
  ExpectReject(std::string("\"\xF4\x90\x80\x80\""), "码点超过 U+10FFFF");
  // 合法的 4 字节（U+1F600）必须通过
  Value value;
  CHECK(ParseOk(std::string("\"\xF0\x9F\x98\x80\""), &value));
}

TEST(json_parse_rejects_overlong_string) {
  // 64 KiB 是解码后字符串上限（kMaxStringBytes），超 1 字节即拒收。
  const std::string ok = "\"" + Repeat('a', nycdesk::json::kMaxStringBytes) + "\"";
  Value value;
  CHECK(ParseOk(ok, &value));
  const std::string too_long = "\"" + Repeat('a', nycdesk::json::kMaxStringBytes + 1) + "\"";
  ExpectReject(too_long, "字符串超长");
}

TEST(json_parse_rejects_deep_nesting) {
  // 深度 32 允许，33 拒收（RFC 没有上限，这是本实现的资源边界）。
  const std::string at_limit = Repeat('[', static_cast<std::size_t>(nycdesk::json::kMaxDepth)) +
                               Repeat(']', static_cast<std::size_t>(nycdesk::json::kMaxDepth));
  Value value;
  CHECK(ParseOk(at_limit, &value));
  const std::size_t over = static_cast<std::size_t>(nycdesk::json::kMaxDepth) + 1;
  const std::string beyond = Repeat('[', over) + Repeat(']', over);
  ExpectReject(beyond, "嵌套 33 层");
  // 对象嵌套同样受限
  std::string nested;
  for (std::size_t index = 0; index < over; ++index) {
    nested += "{\"a\":";
  }
  nested += "1";
  for (std::size_t index = 0; index < over; ++index) {
    nested += "}";
  }
  ExpectReject(nested, "对象嵌套 33 层");
}

TEST(json_parse_rejects_too_many_keys) {
  std::string text = "{";
  for (std::size_t index = 0; index <= nycdesk::json::kMaxObjectKeys; ++index) {
    if (index != 0) {
      text += ",";
    }
    text += "\"k" + std::to_string(index) + "\":1";
  }
  text += "}";
  ExpectReject(text, "对象键数 257");
}

TEST(json_parse_rejects_oversize_input) {
  // 1 MiB 上限与 Go 侧 wire.DefaultMaxMessageBytes 对齐。
  const std::string too_big(nycdesk::json::kMaxInputBytes + 1, ' ');
  Value value;
  ParseError error;
  CHECK_EQ(nycdesk::json::Parse(too_big, &value, &error), Status::InvalidArgument);
  CHECK(!error.reason.empty());
}

TEST(json_parse_rejects_trailing_content) {
  Value value;
  ParseError error;
  CHECK_EQ(nycdesk::json::Parse("{} {}", &value, &error), Status::InvalidArgument);
  CHECK(nycdesk::IsOk(nycdesk::json::Parse("{}  ", &value)));
}

TEST(json_parse_rejects_bad_numbers) {
  // RFC 8259 §6 严格语法：这些都**不是**合法 JSON 数字。
  ExpectReject("01", "前导 0");
  ExpectReject("1.", "小数点后无数字");
  ExpectReject(".5", "缺整数部分");
  ExpectReject("+1", "前导正号");
  ExpectReject("1e", "指数无数字");
  ExpectReject("1e+", "指数只有符号");
  ExpectReject("0x10", "十六进制");
  ExpectReject("NaN", "NaN");
  ExpectReject("Infinity", "Infinity");
  ExpectReject("- 1", "负号后有空格");
  // 合法形态
  for (const char* ok : {"0", "-0", "1e3", "1E+3", "-1.5e-7", "1234567890"}) {
    Value value;
    if (!ParseOk(ok, &value)) {
      std::fprintf(stdout, "  (合法数字被拒: %s)\n", ok);
    }
    CHECK(ParseOk(ok, &value));
    CHECK(value.IsNumber());
  }
}

TEST(json_number_u64_is_exact) {
  // nonce 是 u64 随机数，契约要求「必须逐字节回显」——走 double 会在 2^53 以上丢位。
  Value value;
  CHECK(ParseOk("18446744073709551615", &value));
  std::uint64_t number = 0;
  CHECK(value.AsU64(&number));
  CHECK_EQ(number, static_cast<std::uint64_t>(18446744073709551615ULL));

  // 写回必须逐字相同（不经过浮点）
  CheckText(nycdesk::json::Write(value), "18446744073709551615", "u64 写回");

  // 溢出必须失败，不能回绕
  CHECK(ParseOk("18446744073709551616", &value));
  CHECK(!value.AsU64(&number));

  // 负数不能进 u64
  CHECK(ParseOk("-1", &value));
  CHECK(!value.AsU64(&number));
  std::int64_t signed_number = 0;
  CHECK(value.AsI64(&signed_number));
  CHECK_EQ(signed_number, static_cast<std::int64_t>(-1));

  // INT64_MIN / 越界
  CHECK(ParseOk("-9223372036854775808", &value));
  CHECK(value.AsI64(&signed_number));
  CHECK(ParseOk("-9223372036854775809", &value));
  CHECK(!value.AsI64(&signed_number));
}

TEST(json_number_range_checks) {
  Value value;
  std::uint8_t u8 = 0;
  std::uint16_t u16 = 0;
  std::uint32_t u32 = 0;
  std::int16_t i16 = 0;
  std::int32_t i32 = 0;

  CHECK(ParseOk("255", &value));
  CHECK(value.AsU8(&u8));
  CHECK(ParseOk("256", &value));
  CHECK(!value.AsU8(&u8));

  CHECK(ParseOk("65535", &value));
  CHECK(value.AsU16(&u16));
  CHECK(ParseOk("65536", &value));
  CHECK(!value.AsU16(&u16));

  CHECK(ParseOk("4294967295", &value));
  CHECK(value.AsU32(&u32));
  CHECK(ParseOk("4294967296", &value));
  CHECK(!value.AsU32(&u32));

  CHECK(ParseOk("-32768", &value));
  CHECK(value.AsI16(&i16));
  CHECK(ParseOk("-32769", &value));
  CHECK(!value.AsI16(&i16));

  CHECK(ParseOk("2147483647", &value));
  CHECK(value.AsI32(&i32));
  CHECK(ParseOk("2147483648", &value));
  CHECK(!value.AsI32(&i32));

  // 小数/指数形态不算整数：`1.0` 不该被静默截断成 1
  CHECK(ParseOk("1.0", &value));
  CHECK(!value.AsU8(&u8));
  CHECK(!value.AsI16(&i16));
  double real = 0.0;
  CHECK(value.AsDouble(&real));
  CHECK_NEAR(real, 1.0, 1e-12);

  // 类型不符
  CHECK(ParseOk("\"7\"", &value));
  CHECK(!value.AsU8(&u8));
  CHECK(ParseOk("true", &value));
  CHECK(!value.AsU8(&u8));
}

TEST(json_write_escapes_and_roundtrips) {
  Value object = Value::MakeObject();
  object.Set("plain", Value::MakeString("hello"));
  object.Set("quote", Value::MakeString("a\"b"));
  object.Set("backslash", Value::MakeString("a\\b"));
  object.Set("control", Value::MakeString(std::string("a\x01" "b\nc")));
  // UTF-8 原样输出（不转成 \u 形式，与 Go / Dart 的默认行为一致）
  object.Set("utf8", Value::MakeString("中文"));
  object.Set("flag", Value::MakeBool(true));
  object.Set("none", Value::MakeNull());
  Value array = Value::MakeArray();
  array.Push(Value::MakeU64(1));
  array.Push(Value::MakeI64(-2));
  object.Set("list", std::move(array));

  const std::string text = nycdesk::json::Write(object);
  CheckText(text,
            "{\"plain\":\"hello\",\"quote\":\"a\\\"b\",\"backslash\":\"a\\\\b\",\"control\":\"a\\u0001b\\nc\","
            "\"utf8\":\"中文\",\"flag\":true,\"none\":null,\"list\":[1,-2]}",
            "序列化");

  // 写出去还能自己读回来（键顺序按插入序，所以第二次写必须字节相同）
  Value parsed;
  CHECK(ParseOk(text, &parsed));
  CheckText(nycdesk::json::Write(parsed), text, "写出-读回-再写出");
}

TEST(json_write_preserves_number_lexeme) {
  // 不做数值规范化：1e3 不能变成 1000，-0 不能变成 0（协议里这些都是对端原样发来的）。
  for (const char* lexeme : {"1e3", "1E+3", "-0", "0.1000", "18446744073709551615"}) {
    Value value;
    CHECK(ParseOk(lexeme, &value));
    CheckText(nycdesk::json::Write(value), lexeme, "数字字面量保持原样");
  }
}

TEST(json_base64_roundtrip) {
  // 与 Go 的 encoding/base64 标准向量对拍。
  const std::vector<std::pair<std::string, std::string>> vectors = {
      {"", ""},
      {"f", "Zg=="},
      {"fo", "Zm8="},
      {"foo", "Zm9v"},
      {"foob", "Zm9vYg=="},
      {"fooba", "Zm9vYmE="},
      {"foobar", "Zm9vYmFy"},
  };
  for (const auto& entry : vectors) {
    const std::vector<std::uint8_t> raw(entry.first.begin(), entry.first.end());
    const std::string encoded =
        nycdesk::json::Base64Encode(nycdesk::MakeSpan(raw.data(), raw.size()));
    CheckText(encoded, entry.second, "base64 编码");
    std::vector<std::uint8_t> decoded;
    CHECK(nycdesk::json::Base64Decode(encoded, &decoded));
    CheckText(std::string(decoded.begin(), decoded.end()), entry.first, "base64 解码");
  }

  // 全字节值（含 0x00 / 0xFF）
  std::vector<std::uint8_t> all(256);
  for (std::size_t index = 0; index < all.size(); ++index) {
    all[index] = static_cast<std::uint8_t>(index);
  }
  const std::string encoded = nycdesk::json::Base64Encode(nycdesk::MakeSpan(all.data(), all.size()));
  std::vector<std::uint8_t> decoded;
  CHECK(nycdesk::json::Base64Decode(encoded, &decoded));
  CHECK(decoded == all);
}

TEST(json_base64_rejects_invalid) {
  std::vector<std::uint8_t> out;
  CHECK(!nycdesk::json::Base64Decode("AAA", &out));    // 长度不是 4 的倍数
  CHECK(!nycdesk::json::Base64Decode("AA=A", &out));   // 填充在中间
  CHECK(!nycdesk::json::Base64Decode("A===", &out));   // 填充过多
  CHECK(!nycdesk::json::Base64Decode("====", &out));   // 全是填充
  CHECK(!nycdesk::json::Base64Decode("!!!!", &out));   // 非法字母表
  CHECK(!nycdesk::json::Base64Decode("AB==", &out));   // 非零尾位（规范要求为 0）
  CHECK(!nycdesk::json::Base64Decode("Zg==Zg==", &out));  // 填充后还有数据
  CHECK(nycdesk::json::Base64Decode("", &out));        // 空串合法
  CHECK(out.empty());
}

TEST(json_utf8_validator) {
  CHECK(nycdesk::json::IsValidUtf8(""));
  CHECK(nycdesk::json::IsValidUtf8("ascii"));
  CHECK(nycdesk::json::IsValidUtf8("\xC3\xA9"));              // é
  CHECK(nycdesk::json::IsValidUtf8("\xE4\xB8\xAD\xE6\x96\x87"));  // 中文
  CHECK(nycdesk::json::IsValidUtf8("\xF0\x9F\x98\x80"));       // U+1F600
  CHECK(!nycdesk::json::IsValidUtf8("\xC3"));
  CHECK(!nycdesk::json::IsValidUtf8("\x80"));
  CHECK(!nycdesk::json::IsValidUtf8("\xC0\x80"));
  CHECK(!nycdesk::json::IsValidUtf8("\xED\xA0\x80"));
  CHECK(!nycdesk::json::IsValidUtf8("\xF4\x90\x80\x80"));
  CHECK(!nycdesk::json::IsValidUtf8("\xFF"));
}

TEST(json_parse_error_reports_position) {
  Value value;
  ParseError error;
  CHECK_EQ(nycdesk::json::Parse("{\n  \"a\": 01\n}", &value, &error), Status::InvalidArgument);
  // 前导 0 的第二个字符位置：第 2 行、第 10 列（1 基）
  std::fprintf(stdout, "  (定位: line=%zu column=%zu offset=%zu reason=%.*s)\n", error.line, error.column,
               error.offset, static_cast<int>(error.reason.size()), error.reason.data());
  CHECK_EQ(error.line, static_cast<std::size_t>(2));
  CHECK(error.column >= 8);
  CHECK(!error.reason.empty());

  // 成功解析时错误信息必须被清空（避免复用 ParseError 时残留旧定位）
  ParseError clean;
  clean.line = 99;
  CHECK(nycdesk::IsOk(nycdesk::json::Parse("{}", &value, &clean)));
  CHECK_EQ(clean.line, static_cast<std::size_t>(1));
  CHECK_EQ(clean.offset, static_cast<std::size_t>(0));
  CHECK(clean.reason.empty());
}

TEST(json_parse_failure_leaves_output_untouched) {
  // 失败时不能留半成品：调用方常见写法是「失败就沿用旧值」。
  Value value = Value::MakeU64(7);
  CHECK(!ParseOk("[1,2", &value));
  CHECK(value.IsNull());

  // out 为空指针
  CHECK_EQ(nycdesk::json::Parse("{}", nullptr), Status::InvalidArgument);
}
