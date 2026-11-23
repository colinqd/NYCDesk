// keymap 套件：扫描码校验 + VK→set-1 兼容表（仅 --legacy-vk 路径用）。
//
// 期望值全部逐字来自 docs/contracts.md §4 与 Set 1 键盘扫描码表，
// 不在这里「推导」，避免实现和测试一起错。

#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/common/types.hpp"
#include "nycdesk/input/keymap.hpp"

namespace {

using nycdesk::ScanCode;
using nycdesk::Status;
using nycdesk::input::TryVkToScanCode;
using nycdesk::input::TryVkToScanCodeEx;
using nycdesk::input::ValidateScanCode;

ScanCode MapVk(std::uint32_t vk) {
  ScanCode code = 0xFFFF;  // 故意填非 0 的值，验证「未知 VK 不改动 out」
  CHECK(TryVkToScanCode(vk, &code));
  return code;
}

}  // namespace

// contracts.md §4 的逐字样例。
TEST(keymap_contract_examples) {
  CHECK_EQ(ValidateScanCode(0x001E), Status::Ok);  // A
  CHECK_EQ(ValidateScanCode(0x014B), Status::Ok);  // 左方向键（E0 0x4B）
  CHECK_EQ(ValidateScanCode(0x011C), Status::Ok);  // 小键盘回车（E0 0x1C）
}

// 「扩展位放高字节」、低字节 0、保留位非 0 都必须拒收。
TEST(keymap_rejects_illegal_layouts) {
  CHECK_EQ(ValidateScanCode(0x1E00), Status::InvalidArgument);  // A 的扩展位错位写法
  CHECK_EQ(ValidateScanCode(0xE04B), Status::InvalidArgument);  // 把 E0 前缀当高字节
  CHECK_EQ(ValidateScanCode(0xE11C), Status::InvalidArgument);
  CHECK_EQ(ValidateScanCode(0x024B), Status::InvalidArgument);  // 保留位 bit9
  CHECK_EQ(ValidateScanCode(0x0000), Status::InvalidArgument);  // 低字节 0
  CHECK_EQ(ValidateScanCode(0x0100), Status::InvalidArgument);  // 只有扩展位、没有扫描码
}

TEST(keymap_maps_letters_and_digits) {
  CHECK_EQ(MapVk('A'), static_cast<ScanCode>(0x001E));
  CHECK_EQ(MapVk('B'), static_cast<ScanCode>(0x0030));
  CHECK_EQ(MapVk('Q'), static_cast<ScanCode>(0x0010));
  CHECK_EQ(MapVk('M'), static_cast<ScanCode>(0x0032));
  CHECK_EQ(MapVk('Z'), static_cast<ScanCode>(0x002C));

  CHECK_EQ(MapVk('1'), static_cast<ScanCode>(0x0002));
  CHECK_EQ(MapVk('0'), static_cast<ScanCode>(0x000B));
  CHECK_EQ(MapVk('9'), static_cast<ScanCode>(0x000A));
}

TEST(keymap_maps_navigation_and_function_keys) {
  CHECK_EQ(MapVk(0x25), static_cast<ScanCode>(0x014B));  // VK_LEFT
  CHECK_EQ(MapVk(0x26), static_cast<ScanCode>(0x0148));  // VK_UP
  CHECK_EQ(MapVk(0x27), static_cast<ScanCode>(0x014D));  // VK_RIGHT
  CHECK_EQ(MapVk(0x28), static_cast<ScanCode>(0x0150));  // VK_DOWN
  CHECK_EQ(MapVk(0x24), static_cast<ScanCode>(0x0147));  // VK_HOME
  CHECK_EQ(MapVk(0x23), static_cast<ScanCode>(0x014F));  // VK_END
  CHECK_EQ(MapVk(0x21), static_cast<ScanCode>(0x0149));  // VK_PRIOR（PgUp）
  CHECK_EQ(MapVk(0x22), static_cast<ScanCode>(0x0151));  // VK_NEXT（PgDn）
  CHECK_EQ(MapVk(0x2E), static_cast<ScanCode>(0x0153));  // VK_DELETE

  CHECK_EQ(MapVk(0x70), static_cast<ScanCode>(0x003B));  // F1
  CHECK_EQ(MapVk(0x7B), static_cast<ScanCode>(0x0058));  // F12
}

TEST(keymap_maps_modifiers_and_editing_keys) {
  CHECK_EQ(MapVk(0x10), static_cast<ScanCode>(0x002A));  // VK_SHIFT
  CHECK_EQ(MapVk(0xA0), static_cast<ScanCode>(0x002A));  // VK_LSHIFT
  CHECK_EQ(MapVk(0xA1), static_cast<ScanCode>(0x0036));  // VK_RSHIFT
  CHECK_EQ(MapVk(0x11), static_cast<ScanCode>(0x001D));  // VK_CONTROL
  CHECK_EQ(MapVk(0xA2), static_cast<ScanCode>(0x001D));  // VK_LCONTROL
  CHECK_EQ(MapVk(0xA3), static_cast<ScanCode>(0x011D));  // VK_RCONTROL（E0 0x1D）
  CHECK_EQ(MapVk(0x12), static_cast<ScanCode>(0x0038));  // VK_MENU
  CHECK_EQ(MapVk(0xA4), static_cast<ScanCode>(0x0038));  // VK_LMENU
  CHECK_EQ(MapVk(0xA5), static_cast<ScanCode>(0x0138));  // VK_RMENU（E0 0x38）

  CHECK_EQ(MapVk(0x0D), static_cast<ScanCode>(0x001C));  // Enter（主键盘）
  CHECK_EQ(MapVk(0x20), static_cast<ScanCode>(0x0039));  // Space
  CHECK_EQ(MapVk(0x09), static_cast<ScanCode>(0x000F));  // Tab
  CHECK_EQ(MapVk(0x1B), static_cast<ScanCode>(0x0001));  // Esc
  CHECK_EQ(MapVk(0x08), static_cast<ScanCode>(0x000E));  // Backspace
}

// 小键盘：0–9 不带 E0，运算符里只有 Divide 是 E0；回车靠扩展位区分。
TEST(keymap_maps_numpad) {
  CHECK_EQ(MapVk(0x60), static_cast<ScanCode>(0x0052));  // Numpad 0
  CHECK_EQ(MapVk(0x61), static_cast<ScanCode>(0x004F));  // Numpad 1
  CHECK_EQ(MapVk(0x64), static_cast<ScanCode>(0x004B));  // Numpad 4
  CHECK_EQ(MapVk(0x69), static_cast<ScanCode>(0x0049));  // Numpad 9

  CHECK_EQ(MapVk(0x6A), static_cast<ScanCode>(0x0037));  // Multiply *
  CHECK_EQ(MapVk(0x6B), static_cast<ScanCode>(0x004E));  // Add +
  CHECK_EQ(MapVk(0x6D), static_cast<ScanCode>(0x004A));  // Subtract -
  CHECK_EQ(MapVk(0x6E), static_cast<ScanCode>(0x0053));  // Decimal .
  CHECK_EQ(MapVk(0x6F), static_cast<ScanCode>(0x0135));  // Divide（E0 0x35）

  ScanCode code = 0;
  CHECK(TryVkToScanCodeEx(0x0D, true, &code));
  CHECK_EQ(code, static_cast<ScanCode>(0x011C));  // 小键盘回车（E0 0x1C）
  CHECK(TryVkToScanCodeEx(0x0D, false, &code));
  CHECK_EQ(code, static_cast<ScanCode>(0x001C));  // 主键盘回车
}

// 未知 VK 返回 false，且不得改动 out（否则调用方可能注入上一次的残留键）。
TEST(keymap_unknown_vk_does_not_touch_out) {
  ScanCode code = 0x1234;
  CHECK(!TryVkToScanCode(0x07, &code));  // 未定义 VK
  CHECK_EQ(code, static_cast<ScanCode>(0x1234));
  CHECK(!TryVkToScanCode(0xFFFF, &code));
  CHECK_EQ(code, static_cast<ScanCode>(0x1234));
  CHECK(!TryVkToScanCode(0x41, nullptr));
}
