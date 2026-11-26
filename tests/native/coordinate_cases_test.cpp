// 三端坐标一致性的 C++ 一端（Q4 / 1.7）。
//
// 为什么 C++ 验的是「宿主半条链路」：桌面端（Dart）与 Android（Kotlin）把点击换算成
// 归一坐标，C++ 侧（DisplayMap）把归一坐标落回物理像素。三端对同一组几何输入要得到
// 同一个结果，落点这一半就必须用同一份期望值验——否则「控制器算对了、宿主落错了」
// 这种错位在两端各自的单测里都看不出来。
//
// 期望值全部来自 tests/fixtures/geometry/coordinate_cases.json，测试不重算几何。
// 容差 0 像素：文件里的 frameX/frameY 与 DisplayMap 用同一个 canonical 口径
// （归一化 [0,1] 满射到像素 [0,w-1]，即 round((norm/10000)*(w-1))），逐像素精确。
// 放宽到 ±1 会把「差一格」这种跨端口径错位吸收掉，那正是本测试要防的事。

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "mini_test.hpp"
#include "nycdesk/common/display_map.hpp"
#include "nycdesk/json/json.hpp"

#ifndef NYCDESK_COORDINATE_FIXTURE
#error "NYCDESK_COORDINATE_FIXTURE 未定义：native/CMakeLists.txt 必须把 coordinate_cases.json 的绝对路径传进来"
#endif

namespace {

using nycdesk::AbsPoint;
using nycdesk::DisplayInfo;
using nycdesk::DisplayMap;
using nycdesk::NormPoint;
using nycdesk::json::Value;

struct Case {
  std::string id;
  std::string mode;
  std::int64_t frame_w = 0;
  std::int64_t frame_h = 0;
  std::int64_t norm_x = 0;
  std::int64_t norm_y = 0;
  std::int64_t frame_x = 0;
  std::int64_t frame_y = 0;
  std::int64_t display_x = 0;
  std::int64_t display_y = 0;
};

void Report(const std::string& message) { nycdesk::test::Fail(__FILE__, __LINE__, message); }

bool ReadInt(const Value& object, const char* key, std::int64_t* out) {
  const Value* value = object.Find(key);
  if (value == nullptr || !value->AsI64(out)) {
    Report(std::string("字段缺失或不是整数：") + key);
    return false;
  }
  return true;
}

bool ReadString(const Value& object, const char* key, std::string* out) {
  const Value* value = object.Find(key);
  std::string_view text;
  if (value == nullptr || !value->AsString(&text)) {
    Report(std::string("字段缺失或不是字符串：") + key);
    return false;
  }
  *out = std::string(text);
  return true;
}

bool ReadObject(const Value& object, const char* key, const Value** out) {
  const Value* value = object.Find(key);
  if (value == nullptr || value->type() != nycdesk::json::Type::Object) {
    Report(std::string("字段缺失或不是对象：") + key);
    return false;
  }
  *out = value;
  return true;
}

// 用例文件读不动就直接红：静默跳过会让「三端一致」变成空跑。
std::vector<Case> LoadCases(std::int64_t* norm_scale) {
  std::vector<Case> cases;
  std::ifstream stream(NYCDESK_COORDINATE_FIXTURE, std::ios::binary);
  if (!stream) {
    Report(std::string("读不到用例文件：") + NYCDESK_COORDINATE_FIXTURE);
    return cases;
  }
  const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
  Value document;
  nycdesk::json::ParseError error;
  if (!nycdesk::IsOk(nycdesk::json::Parse(text, &document, &error))) {
    Report(std::string("用例文件不是合法 JSON：") + std::string(error.reason));
    return cases;
  }
  if (!ReadInt(document, "norm_scale", norm_scale)) {
    return cases;
  }
  const Value* list = document.Find("cases");
  if (list == nullptr || list->type() != nycdesk::json::Type::Array) {
    Report("用例文件缺少 cases 数组");
    return cases;
  }
  for (std::size_t index = 0;; ++index) {
    const Value* item = nullptr;
    if (!list->TryAt(index, &item)) {
      break;
    }
    Case entry;
    if (!ReadString(*item, "id", &entry.id) || !ReadString(*item, "mode", &entry.mode)) {
      continue;
    }
    const Value* frame = nullptr;
    const Value* expect = nullptr;
    if (!ReadObject(*item, "frame", &frame) || !ReadObject(*item, "expect", &expect)) {
      continue;
    }
    if (!ReadInt(*frame, "w", &entry.frame_w) || !ReadInt(*frame, "h", &entry.frame_h) ||
        !ReadInt(*expect, "normX", &entry.norm_x) || !ReadInt(*expect, "normY", &entry.norm_y) ||
        !ReadInt(*expect, "frameX", &entry.frame_x) || !ReadInt(*expect, "frameY", &entry.frame_y)) {
      continue;
    }
    const Value* display = item->Find("display");
    if (display != nullptr) {
      if (!ReadInt(*display, "x", &entry.display_x) || !ReadInt(*display, "y", &entry.display_y)) {
        continue;
      }
    }
    cases.push_back(entry);
  }
  return cases;
}

// 协议口径：wire 的 x_norm 是 0..norm_scale 的整数，DisplayMap 收 [0,1] 的 NormPoint。
// 转换按协议定义做，不借用任何几何实现。
NormPoint ToNorm(std::int64_t x, std::int64_t y, std::int64_t norm_scale) {
  const float scale = static_cast<float>(norm_scale);
  return NormPoint{static_cast<float>(x) / scale, static_cast<float>(y) / scale};
}

}  // namespace

TEST(coordinate_cases_norm_lands_on_clicked_pixel) {
  std::int64_t norm_scale = 0;
  const std::vector<Case> cases = LoadCases(&norm_scale);
  CHECK(norm_scale == 10000);
  CHECK(cases.size() >= 8);
  if (cases.empty()) {
    return;
  }

  bool saw_fit = false;
  bool saw_fill = false;
  bool saw_actual = false;
  bool saw_second_display = false;
  for (const Case& item : cases) {
    saw_fit = saw_fit || item.mode == "fit";
    saw_fill = saw_fill || item.mode == "fill";
    saw_actual = saw_actual || item.mode == "actual";
    saw_second_display = saw_second_display || item.display_x != 0;
  }
  CHECK(saw_fit);
  CHECK(saw_fill);
  CHECK(saw_actual);
  CHECK(saw_second_display);

  for (const Case& item : cases) {
    DisplayInfo display;
    display.id = 1;
    display.x = static_cast<std::int32_t>(item.display_x);
    display.y = static_cast<std::int32_t>(item.display_y);
    display.width = static_cast<std::uint32_t>(item.frame_w);
    display.height = static_cast<std::uint32_t>(item.frame_h);
    display.primary = true;

    DisplayMap map;
    CHECK(nycdesk::IsOk(map.SetDisplays({display})));
    const DisplayInfo* target = map.Find(0);
    CHECK(target != nullptr);
    if (target == nullptr) {
      continue;
    }

    const AbsPoint physical = map.ToPhysical(*target, ToNorm(item.norm_x, item.norm_y, norm_scale));
    const std::int64_t expect_x = item.display_x + item.frame_x;
    const std::int64_t expect_y = item.display_y + item.frame_y;
    if (std::llabs(static_cast<long long>(physical.x) - expect_x) > 0) {
      Report("用例 " + item.id + " 落点 X 偏了：实际 " + std::to_string(physical.x) + "，期望 " +
             std::to_string(expect_x));
    }
    if (std::llabs(static_cast<long long>(physical.y) - expect_y) > 0) {
      Report("用例 " + item.id + " 落点 Y 偏了：实际 " + std::to_string(physical.y) + "，期望 " +
             std::to_string(expect_y));
    }
  }
}
