// keymap_evdev 套件：set-1 扫描码 → evdev KEY_*。
//
// 期望值来自 Linux input-event-codes.h 的数值表（与 input/keymap_test.cpp 的 set-1 表同源），
// 不在这里「推导」：实现与测试各自独立抄一份常量，任何一边写错都会立刻暴露。

#include <cstdint>

#include "keymap_evdev.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/common/types.hpp"

namespace {

using nycdesk::ScanCode;
using nycdesk::Status;
using nycdesk::linux_media::TryScanCodeToEvdev;

std::uint16_t MapScan(ScanCode code) {
  std::uint16_t evdev = 0xBEEF;  // 故意填非 0：失败时能看出是否被改动
  CHECK_EQ(TryScanCodeToEvdev(code, &evdev), Status::Ok);
  return evdev;
}

}  // namespace

// 26 个字母：evdev 的 KEY_A..KEY_Z 并不按字母顺序，必须逐项核对。
TEST(keymap_evdev_maps_letters) {
  CHECK_EQ(MapScan(0x001E), 30u);  // A
  CHECK_EQ(MapScan(0x0030), 48u);  // B
  CHECK_EQ(MapScan(0x002E), 46u);  // C
  CHECK_EQ(MapScan(0x0020), 32u);  // D
  CHECK_EQ(MapScan(0x0012), 18u);  // E
  CHECK_EQ(MapScan(0x0021), 33u);  // F
  CHECK_EQ(MapScan(0x0022), 34u);  // G
  CHECK_EQ(MapScan(0x0023), 35u);  // H
  CHECK_EQ(MapScan(0x0017), 23u);  // I
  CHECK_EQ(MapScan(0x0024), 36u);  // J
  CHECK_EQ(MapScan(0x0025), 37u);  // K
  CHECK_EQ(MapScan(0x0026), 38u);  // L
  CHECK_EQ(MapScan(0x0032), 50u);  // M
  CHECK_EQ(MapScan(0x0031), 49u);  // N
  CHECK_EQ(MapScan(0x0018), 24u);  // O
  CHECK_EQ(MapScan(0x0019), 25u);  // P
  CHECK_EQ(MapScan(0x0010), 16u);  // Q
  CHECK_EQ(MapScan(0x0013), 19u);  // R
  CHECK_EQ(MapScan(0x001F), 31u);  // S
  CHECK_EQ(MapScan(0x0014), 20u);  // T
  CHECK_EQ(MapScan(0x0016), 22u);  // U
  CHECK_EQ(MapScan(0x002F), 47u);  // V
  CHECK_EQ(MapScan(0x0011), 17u);  // W
  CHECK_EQ(MapScan(0x002D), 45u);  // X
  CHECK_EQ(MapScan(0x0015), 21u);  // Y
  CHECK_EQ(MapScan(0x002C), 44u);  // Z
}

// 主键盘 1..0：evdev KEY_1..KEY_0 是连续的 2..11，但 0 在最后。
TEST(keymap_evdev_maps_digits) {
  CHECK_EQ(MapScan(0x000B), 11u);  // 0
  CHECK_EQ(MapScan(0x0002), 2u);   // 1
  CHECK_EQ(MapScan(0x0003), 3u);   // 2
  CHECK_EQ(MapScan(0x0004), 4u);   // 3
  CHECK_EQ(MapScan(0x0005), 5u);   // 4
  CHECK_EQ(MapScan(0x0006), 6u);   // 5
  CHECK_EQ(MapScan(0x0007), 7u);   // 6
  CHECK_EQ(MapScan(0x0008), 8u);   // 7
  CHECK_EQ(MapScan(0x0009), 9u);   // 8
  CHECK_EQ(MapScan(0x000A), 10u);  // 9
}

// 编辑/控制键必须覆盖任务书点名的 5 个：Esc/Tab/Enter/Space/Backspace。
TEST(keymap_evdev_maps_editing_keys) {
  CHECK_EQ(MapScan(0x0001), 1u);   // Esc       KEY_ESC
  CHECK_EQ(MapScan(0x000E), 14u);  // Backspace KEY_BACKSPACE
  CHECK_EQ(MapScan(0x000F), 15u);  // Tab       KEY_TAB
  CHECK_EQ(MapScan(0x001C), 28u);  // Enter     KEY_ENTER
  CHECK_EQ(MapScan(0x0039), 57u);  // Space     KEY_SPACE
}

// 方向键带 E0 扩展位；与非扩展的小键盘数字是不同物理键。
TEST(keymap_evdev_maps_arrows_with_extended_bit) {
  CHECK_EQ(MapScan(0x014B), 105u);  // Left      KEY_LEFT
  CHECK_EQ(MapScan(0x0148), 103u);  // Up        KEY_UP
  CHECK_EQ(MapScan(0x014D), 106u);  // Right     KEY_RIGHT
  CHECK_EQ(MapScan(0x0150), 108u);  // Down      KEY_DOWN
}

// 扩展位必须参与查表：0x004B 是小键盘 4，0x014B 才是方向左。
TEST(keymap_evdev_keeps_extended_and_numpad_apart) {
  CHECK_EQ(MapScan(0x004B), 75u);   // KP 4      KEY_KP4
  CHECK_EQ(MapScan(0x014B), 105u);  // Left      KEY_LEFT
  CHECK_EQ(MapScan(0x011C), 96u);   // KP Enter  KEY_KPENTER
  CHECK_EQ(MapScan(0x001C), 28u);   // Enter     KEY_ENTER
  CHECK_EQ(MapScan(0x011D), 97u);   // RightCtrl KEY_RIGHTCTRL
  CHECK_EQ(MapScan(0x001D), 29u);   // LeftCtrl  KEY_LEFTCTRL
  CHECK_EQ(MapScan(0x0138), 100u);  // RightAlt  KEY_RIGHTALT
  CHECK_EQ(MapScan(0x0038), 56u);   // LeftAlt   KEY_LEFTALT
}

// 修饰键左右分开：wire 用不同扫描码区分，映射不能合并成同一个键码。
TEST(keymap_evdev_maps_modifiers) {
  CHECK_EQ(MapScan(0x002A), 42u);   // LeftShift  KEY_LEFTSHIFT
  CHECK_EQ(MapScan(0x0036), 54u);   // RightShift KEY_RIGHTSHIFT
  CHECK_EQ(MapScan(0x001D), 29u);   // LeftCtrl   KEY_LEFTCTRL
  CHECK_EQ(MapScan(0x011D), 97u);   // RightCtrl  KEY_RIGHTCTRL
  CHECK_EQ(MapScan(0x0038), 56u);   // LeftAlt    KEY_LEFTALT
  CHECK_EQ(MapScan(0x0138), 100u);  // RightAlt   KEY_RIGHTALT
}

// 功能键覆盖 F1/F12 两个端点，防止表被截断。
TEST(keymap_evdev_maps_function_keys) {
  CHECK_EQ(MapScan(0x003B), 59u);  // F1
  CHECK_EQ(MapScan(0x0044), 68u);  // F10
  CHECK_EQ(MapScan(0x0057), 87u);  // F11
  CHECK_EQ(MapScan(0x0058), 88u);  // F12
}

// 非法扫描码必须拒绝，且不得改动输出（否则会注入上一次的残留键）。
TEST(keymap_evdev_rejects_illegal_scan_codes) {
  std::uint16_t evdev = 0x1234;
  CHECK_EQ(TryScanCodeToEvdev(0x0000, &evdev), Status::InvalidArgument);  // 低字节 0
  CHECK_EQ(TryScanCodeToEvdev(0x0100, &evdev), Status::InvalidArgument);  // 只有扩展位
  CHECK_EQ(TryScanCodeToEvdev(0xE04B, &evdev), Status::InvalidArgument);  // E0 错位记法
  CHECK_EQ(TryScanCodeToEvdev(0xE11C, &evdev), Status::InvalidArgument);
  CHECK_EQ(TryScanCodeToEvdev(0x1E00, &evdev), Status::InvalidArgument);  // 扩展位放高字节
  CHECK_EQ(TryScanCodeToEvdev(0x024B, &evdev), Status::InvalidArgument);  // 保留位
  CHECK_EQ(evdev, static_cast<std::uint16_t>(0x1234));
}

// 合法但未收录的键返回 NotFound（不是 InvalidArgument），并且同样不改输出：
// 调用方据此「静默丢键」，而不是把它当成协议错误或猜一个邻近键码。
TEST(keymap_evdev_unmapped_key_returns_not_found) {
  std::uint16_t evdev = 0xBEEF;
  CHECK_EQ(TryScanCodeToEvdev(0x0056, &evdev), Status::NotFound);  // OEM 键，合法但未收录
  CHECK_EQ(evdev, static_cast<std::uint16_t>(0xBEEF));
  CHECK_EQ(TryScanCodeToEvdev(0x0156, &evdev), Status::NotFound);  // E0 版本同样未收录
  CHECK_EQ(evdev, static_cast<std::uint16_t>(0xBEEF));
}

TEST(keymap_evdev_rejects_null_out) {
  CHECK_EQ(TryScanCodeToEvdev(0x001E, nullptr), Status::InvalidArgument);
}
