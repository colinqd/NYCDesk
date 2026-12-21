// 口令「字符 → 击键」规划的用例。
//
// 红证：2026-12-21 现场 —— 解锁按钮注入的口令被判 wrong_password，而用户手动敲同一个
// 口令能解锁。差别只在注入方式：手动是扫描码，`TypePassword` 是 KEYEVENTF_UNICODE。
// 这条用例钉住「按布局反查出来的扫描码就是 US 键盘上那个物理键」，也就是手动敲键的等价物。
//
// 布局用 LoadKeyboardLayoutW 显式加载 US（00000409）：这台机器上用户装的是中文输入法，
// 拿默认布局去断言等于把用例绑在「跑测试的机器装了什么」上。
#include "mini_test.hpp"
#include "nycdesk/unlock/type_keys_win.hpp"

#include <windows.h>

#include <string>
#include <vector>

namespace {

using nycdesk::unlock::KeyStroke;
using nycdesk::unlock::PlanScancodeStrokes;

// US 布局的 HKL。加载失败返回 nullptr，用例直接红 —— 静默跳过等于这条用例不存在。
HKL UsLayout() {
  static HKL layout = ::LoadKeyboardLayoutW(L"00000409", KLF_NOTELLSHELL);
  return layout;
}

std::vector<KeyStroke> Plan(const std::wstring& text) {
  std::vector<KeyStroke> strokes;
  const bool ok = PlanScancodeStrokes(text, UsLayout(), &strokes);
  CHECK(ok);
  return strokes;
}

}  // namespace

// 小写字母：US Set-1 的码位，无 Shift。
TEST(unlock_type_keys_maps_lowercase_to_us_scancodes) {
  CHECK(UsLayout() != nullptr);
  const std::vector<KeyStroke> strokes = Plan(L"capy");
  CHECK_EQ(strokes.size(), static_cast<std::size_t>(4));
  // c=0x2E a=0x1E p=0x19 y=0x15（与 Android 侧 ScanCodes.charToScan 同一张表）。
  CHECK_EQ(strokes[0].scan, static_cast<std::uint16_t>(0x2E));
  CHECK_EQ(strokes[1].scan, static_cast<std::uint16_t>(0x1E));
  CHECK_EQ(strokes[2].scan, static_cast<std::uint16_t>(0x19));
  CHECK_EQ(strokes[3].scan, static_cast<std::uint16_t>(0x15));
  for (const KeyStroke& stroke : strokes) {
    CHECK(!stroke.shift);
  }
}

// 大写字母与 Shift 符号：同一个物理键 + Shift。漏掉 Shift 位就是「口令里的大写变成小写」，
// 症状与「口令错」完全一样，所以这一条必须钉死。
TEST(unlock_type_keys_marks_shift_for_uppercase_and_symbols) {
  const std::vector<KeyStroke> upper = Plan(L"A");
  CHECK_EQ(upper.size(), static_cast<std::size_t>(1));
  CHECK_EQ(upper[0].scan, static_cast<std::uint16_t>(0x1E));
  CHECK(upper[0].shift);

  const std::vector<KeyStroke> bang = Plan(L"!");
  CHECK_EQ(bang.size(), static_cast<std::size_t>(1));
  CHECK_EQ(bang[0].scan, static_cast<std::uint16_t>(0x02));
  CHECK(bang[0].shift);

  const std::vector<KeyStroke> digit = Plan(L"1");
  CHECK_EQ(digit.size(), static_cast<std::size_t>(1));
  CHECK_EQ(digit[0].scan, static_cast<std::uint16_t>(0x02));
  CHECK(!digit[0].shift);
}

// 布局里打不出来的字符（中文）必须如实返回 false：调用方据此整段退回 UNICODE 通道。
// 这里返回 true 会让扫描码注入打出一串别的字符 —— 比失败更糟。
TEST(unlock_type_keys_refuses_characters_the_layout_cannot_type) {
  std::vector<KeyStroke> strokes;
  CHECK(!PlanScancodeStrokes(L"\u4e2d", UsLayout(), &strokes));
  CHECK(strokes.empty());
  // 混在 ASCII 里也一样整段拒收，不做「能打的打、不能打的丢」。
  CHECK(!PlanScancodeStrokes(L"abc\u4e2d", UsLayout(), &strokes));
  CHECK(strokes.empty());
}
