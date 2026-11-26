// set-1 扫描码 → evdev KEY_* 映射表实现。
//
// 表里写的是 **Linux input-event-codes 的数值**（不 include <linux/input-event-codes.h>）：
// 本文件保持平台头零依赖，才能在 Windows/WSL 的纯逻辑单测里被编译；
// 数值与注释一一对应，读起来不比宏名差，也不会把内核头拖进构建。
//
// 表的键是**完整 ScanCode**（含 bit 0x0100 扩展位）：0x004B 与 0x014B 是不同物理键，
// 不能先去扩展位再查表，否则方向键会被注入成小键盘 4。

#include "keymap_evdev.hpp"

#include <cstddef>

#include "nycdesk/input/keymap.hpp"
#include "nycdesk/media/scancode.hpp"

namespace nycdesk {
namespace linux_media {
namespace {

struct Entry {
  ScanCode code;
  std::uint16_t evdev;
};

constexpr ScanCode Ext(std::uint8_t scan) noexcept {
  return static_cast<ScanCode>(static_cast<ScanCode>(scan) | kScanCodeExtendedFlag);
}

// 主键区（无 E0）与 evdev 键码数值恰好同构，但仍逐项列出 —— 映射是契约，
// 不能靠「数值刚好一样」这种偶然性，否则将来补键时无法判断哪些是刻意的。
constexpr Entry kTable[] = {
    {0x0001, 1},    // Esc            KEY_ESC
    {0x0002, 2},    // 1              KEY_1
    {0x0003, 3},    // 2              KEY_2
    {0x0004, 4},    // 3              KEY_3
    {0x0005, 5},    // 4              KEY_4
    {0x0006, 6},    // 5              KEY_5
    {0x0007, 7},    // 6              KEY_6
    {0x0008, 8},    // 7              KEY_7
    {0x0009, 9},    // 8              KEY_8
    {0x000A, 10},   // 9              KEY_9
    {0x000B, 11},   // 0              KEY_0
    {0x000E, 14},   // Backspace      KEY_BACKSPACE
    {0x000F, 15},   // Tab            KEY_TAB
    {0x0010, 16},   // Q              KEY_Q
    {0x0011, 17},   // W              KEY_W
    {0x0012, 18},   // E              KEY_E
    {0x0013, 19},   // R              KEY_R
    {0x0014, 20},   // T              KEY_T
    {0x0015, 21},   // Y              KEY_Y
    {0x0016, 22},   // U              KEY_U
    {0x0017, 23},   // I              KEY_I
    {0x0018, 24},   // O              KEY_O
    {0x0019, 25},   // P              KEY_P
    {0x001C, 28},   // Enter          KEY_ENTER
    {0x001D, 29},   // LeftCtrl       KEY_LEFTCTRL
    {0x001E, 30},   // A              KEY_A
    {0x001F, 31},   // S              KEY_S
    {0x0020, 32},   // D              KEY_D
    {0x0021, 33},   // F              KEY_F
    {0x0022, 34},   // G              KEY_G
    {0x0023, 35},   // H              KEY_H
    {0x0024, 36},   // J              KEY_J
    {0x0025, 37},   // K              KEY_K
    {0x0026, 38},   // L              KEY_L
    {0x002A, 42},   // LeftShift      KEY_LEFTSHIFT
    {0x002C, 44},   // Z              KEY_Z
    {0x002D, 45},   // X              KEY_X
    {0x002E, 46},   // C              KEY_C
    {0x002F, 47},   // V              KEY_V
    {0x0030, 48},   // B              KEY_B
    {0x0031, 49},   // N              KEY_N
    {0x0032, 50},   // M              KEY_M
    {0x0036, 54},   // RightShift     KEY_RIGHTSHIFT
    {0x0037, 55},   // KP *           KEY_KPASTERISK
    {0x0038, 56},   // LeftAlt        KEY_LEFTALT
    {0x0039, 57},   // Space          KEY_SPACE
    {0x003A, 58},   // CapsLock       KEY_CAPSLOCK
    {0x003B, 59},   // F1             KEY_F1
    {0x003C, 60},   // F2             KEY_F2
    {0x003D, 61},   // F3             KEY_F3
    {0x003E, 62},   // F4             KEY_F4
    {0x003F, 63},   // F5             KEY_F5
    {0x0040, 64},   // F6             KEY_F6
    {0x0041, 65},   // F7             KEY_F7
    {0x0042, 66},   // F8             KEY_F8
    {0x0043, 67},   // F9             KEY_F9
    {0x0044, 68},   // F10            KEY_F10
    {0x0046, 70},   // ScrollLock     KEY_SCROLLLOCK
    {0x0047, 71},   // KP 7           KEY_KP7
    {0x0048, 72},   // KP 8           KEY_KP8
    {0x0049, 73},   // KP 9           KEY_KP9
    {0x004A, 74},   // KP -           KEY_KPMINUS
    {0x004B, 75},   // KP 4           KEY_KP4
    {0x004C, 76},   // KP 5           KEY_KP5
    {0x004D, 77},   // KP 6           KEY_KP6
    {0x004E, 78},   // KP +           KEY_KPPLUS
    {0x004F, 79},   // KP 1           KEY_KP1
    {0x0050, 80},   // KP 2           KEY_KP2
    {0x0051, 81},   // KP 3           KEY_KP3
    {0x0052, 82},   // KP 0           KEY_KP0
    {0x0053, 83},   // KP .           KEY_KPDOT
    {0x0057, 87},   // F11            KEY_F11
    {0x0058, 88},   // F12            KEY_F12

    // E0 扩展键。
    {Ext(0x1C), 96},   // KP Enter       KEY_KPENTER
    // NumLock 的 make code 是 E0 45，不是 45：0x0045 在 set-1 里不是任何键。
    // 这里曾写成 {0x0045, 69}，于是桌面端按 NumLock（Dart 表是 0x0145）在 Linux 被控端
    // 查表 NotFound 直接丢键——两端各自的单测都绿，谁也没发现。见
    // tests/fixtures/keymap/scancode_contract.json 与 contract 门禁的 scancode_tables。
    {Ext(0x45), 69},   // NumLock        KEY_NUMLOCK
    {Ext(0x1D), 97},   // RightCtrl      KEY_RIGHTCTRL
    {Ext(0x35), 98},   // KP /           KEY_KPSLASH
    {Ext(0x37), 99},   // PrintScreen    KEY_SYSRQ
    {Ext(0x38), 100},  // RightAlt       KEY_RIGHTALT
    {Ext(0x47), 102},  // Home           KEY_HOME
    {Ext(0x48), 103},  // Up             KEY_UP
    {Ext(0x49), 104},  // PageUp         KEY_PAGEUP
    {Ext(0x4B), 105},  // Left           KEY_LEFT
    {Ext(0x4D), 106},  // Right          KEY_RIGHT
    {Ext(0x4F), 107},  // End            KEY_END
    {Ext(0x50), 108},  // Down           KEY_DOWN
    {Ext(0x51), 109},  // PageDown       KEY_PAGEDOWN
    {Ext(0x52), 110},  // Insert         KEY_INSERT
    {Ext(0x53), 111},  // Delete         KEY_DELETE
    {Ext(0x5B), 125},  // LeftWin        KEY_LEFTMETA
    {Ext(0x5C), 126},  // RightWin       KEY_RIGHTMETA
};

}  // namespace

Status TryScanCodeToEvdev(ScanCode code, std::uint16_t* out) noexcept {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  // 合法性只有一份实现（input/keymap.hpp 的包装，底层是 media/scancode.hpp）。
  const Status valid = input::ValidateScanCode(code);
  if (!IsOk(valid)) {
    return valid;
  }
  for (const Entry& entry : kTable) {
    if (entry.code == code) {
      *out = entry.evdev;
      return Status::Ok;
    }
  }
  // 合法但未收录：宁可让调用方丢键，也不猜一个邻近键码（错键比不按键更糟）。
  return Status::NotFound;
}

}  // namespace linux_media
}  // namespace nycdesk
