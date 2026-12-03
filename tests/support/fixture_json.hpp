// 从仓库里的共享夹具（tests/fixtures/*.json）里取字段的几个小函数。
//
// 为什么抽出来：三端一致性用例的**取值方式**是一样的（Find → 断言类型 → 写进结构体），
// 每个用例各写一份 README 级的重复（2026-12-03 实测：coordinate_cases_test 与
// pair_code_test 的两份 ReadString 合成一个新的 dup 块，吃掉 67 token）。dup 是比例制，
// 抽公共段不推高重复率，复制才会。
//
// 失败一律算用例失败（FailureCount + FAIL 行），不返回"静默 false"：夹具写错时必须当场红，
// 否则"三端一致"会被一个读不到字段的空循环满足。

#ifndef NYCDESK_TESTS_SUPPORT_FIXTURE_JSON_HPP_
#define NYCDESK_TESTS_SUPPORT_FIXTURE_JSON_HPP_

#include <cstdint>
#include <string>
#include <string_view>

#include "mini_test.hpp"
#include "nycdesk/json/json.hpp"

namespace nycdesk {
namespace test {

inline bool ReadInt(const json::Value& object, const char* key, std::int64_t* out) {
  const json::Value* value = object.Find(key);
  if (value == nullptr || !value->AsI64(out)) {
    Fail(__FILE__, __LINE__, std::string("字段缺失或不是整数：") + key);
    return false;
  }
  return true;
}

inline bool ReadString(const json::Value& object, const char* key, std::string* out) {
  const json::Value* value = object.Find(key);
  std::string_view text;
  if (value == nullptr || !value->AsString(&text)) {
    Fail(__FILE__, __LINE__, std::string("字段缺失或不是字符串：") + key);
    return false;
  }
  *out = std::string(text);
  return true;
}

inline bool ReadBool(const json::Value& object, const char* key, bool* out) {
  const json::Value* value = object.Find(key);
  if (value == nullptr || !value->AsBool(out)) {
    Fail(__FILE__, __LINE__, std::string("字段缺失或不是布尔：") + key);
    return false;
  }
  return true;
}

inline bool ReadObject(const json::Value& object, const char* key, const json::Value** out) {
  const json::Value* value = object.Find(key);
  if (value == nullptr || value->type() != json::Type::Object) {
    Fail(__FILE__, __LINE__, std::string("字段缺失或不是对象：") + key);
    return false;
  }
  *out = value;
  return true;
}

}  // namespace test
}  // namespace nycdesk

#endif  // NYCDESK_TESTS_SUPPORT_FIXTURE_JSON_HPP_
