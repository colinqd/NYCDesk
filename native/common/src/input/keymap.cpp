// keymap 实现：校验包装 + 常用 VK→set-1 表（只服务 --legacy-vk 兼容路径）。
//
// 表里全部是 Win32 虚拟键码的**数值**（不 include windows.h）：本文件在 native/common，
// 必须能在 MinGW/Linux 上编过单测；用数值常量不会把平台头拖进来，也不影响可读性。

#include "nycdesk/input/keymap.hpp"

#include <cstddef>

#include "nycdesk/media/scancode.hpp"

namespace nycdesk {
namespace input {
namespace {

// Win32 虚拟键码（只列本表用到的）。
constexpr std::uint32_t kVkBack = 0x08;
constexpr std::uint32_t kVkTab = 0x09;
constexpr std::uint32_t kVkReturn = 0x0D;
constexpr std::uint32_t kVkShift = 0x10;
constexpr std::uint32_t kVkControl = 0x11;
constexpr std::uint32_t kVkMenu = 0x12;
constexpr std::uint32_t kVkEscape = 0x1B;
constexpr std::uint32_t kVkSpace = 0x20;
constexpr std::uint32_t kVkPrior = 0x21;
constexpr std::uint32_t kVkNext = 0x22;
constexpr std::uint32_t kVkEnd = 0x23;
constexpr std::uint32_t kVkHome = 0x24;
constexpr std::uint32_t kVkLeft = 0x25;
constexpr std::uint32_t kVkUp = 0x26;
constexpr std::uint32_t kVkRight = 0x27;
constexpr std::uint32_t kVkDown = 0x28;
constexpr std::uint32_t kVkInsert = 0x2D;
constexpr std::uint32_t kVkDelete = 0x2E;
constexpr std::uint32_t kVkLWin = 0x5B;
constexpr std::uint32_t kVkRWin = 0x5C;
constexpr std::uint32_t kVkNumpad0 = 0x60;
constexpr std::uint32_t kVkNumpad9 = 0x69;
constexpr std::uint32_t kVkMultiply = 0x6A;
constexpr std::uint32_t kVkAdd = 0x6B;
constexpr std::uint32_t kVkSeparator = 0x6C;
constexpr std::uint32_t kVkSubtract = 0x6D;
constexpr std::uint32_t kVkDecimal = 0x6E;
constexpr std::uint32_t kVkDivide = 0x6F;
constexpr std::uint32_t kVkF1 = 0x70;
constexpr std::uint32_t kVkF12 = 0x7B;
constexpr std::uint32_t kVkLShift = 0xA0;
constexpr std::uint32_t kVkRShift = 0xA1;
constexpr std::uint32_t kVkLControl = 0xA2;
constexpr std::uint32_t kVkRControl = 0xA3;
constexpr std::uint32_t kVkLMenu = 0xA4;
constexpr std::uint32_t kVkRMenu = 0xA5;

// A–Z 的 set-1 扫描码（索引 = vk - 'A'）。字母在扫描码表里不连续，只能查表。
constexpr std::uint8_t kLetterScan[26] = {
    0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
    0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
};
// 主键盘 0–9（索引 = vk - '0'）。
constexpr std::uint8_t kDigitScan[10] = {0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A};
// F1–F12（索引 = vk - VK_F1）。
constexpr std::uint8_t kFunctionScan[12] = {0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40,
                                            0x41, 0x42, 0x43, 0x44, 0x57, 0x58};
// 小键盘 0–9（索引 = vk - VK_NUMPAD0）。这些键**不带** E0，和方向键是不同物理键。
constexpr std::uint8_t kNumpadScan[10] = {0x52, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49};

ScanCode WithExtended(std::uint8_t scan) noexcept {
  return static_cast<ScanCode>(static_cast<ScanCode>(scan) | kScanCodeExtendedFlag);
}

}  // namespace

Status ValidateScanCode(ScanCode code) noexcept {
  // 规则只有一份实现：media/scancode.hpp。这里不复制位运算，避免两处漂移。
  return IsValidScanCode(code) ? Status::Ok : Status::InvalidArgument;
}

bool TryVkToScanCode(std::uint32_t vk, ScanCode* out) noexcept {
  if (out == nullptr) {
    return false;
  }

  // 连续区间先处理，避免 switch 里写 26 + 10 + 12 + 10 个 case。
  if (vk >= static_cast<std::uint32_t>('A') && vk <= static_cast<std::uint32_t>('Z')) {
    *out = static_cast<ScanCode>(kLetterScan[vk - static_cast<std::uint32_t>('A')]);
    return true;
  }
  if (vk >= static_cast<std::uint32_t>('0') && vk <= static_cast<std::uint32_t>('9')) {
    *out = static_cast<ScanCode>(kDigitScan[vk - static_cast<std::uint32_t>('0')]);
    return true;
  }
  if (vk >= kVkF1 && vk <= kVkF12) {
    *out = static_cast<ScanCode>(kFunctionScan[vk - kVkF1]);
    return true;
  }
  if (vk >= kVkNumpad0 && vk <= kVkNumpad9) {
    *out = static_cast<ScanCode>(kNumpadScan[vk - kVkNumpad0]);
    return true;
  }

  switch (vk) {
    // 修饰键：左右分开映射（右侧 Ctrl/Alt 是 E0 扩展键）。
    case kVkShift:
    case kVkLShift:
      *out = 0x002A;
      return true;
    case kVkRShift:
      *out = 0x0036;
      return true;
    case kVkControl:
    case kVkLControl:
      *out = 0x001D;
      return true;
    case kVkRControl:
      *out = WithExtended(0x1D);
      return true;
    case kVkMenu:
    case kVkLMenu:
      *out = 0x0038;
      return true;
    case kVkRMenu:
      *out = WithExtended(0x38);
      return true;
    case kVkLWin:
      *out = WithExtended(0x5B);
      return true;
    case kVkRWin:
      *out = WithExtended(0x5C);
      return true;

    // 编辑/控制键。
    case kVkEscape:
      *out = 0x0001;
      return true;
    case kVkBack:
      *out = 0x000E;
      return true;
    case kVkTab:
      *out = 0x000F;
      return true;
    case kVkReturn:
      // 主键盘回车；小键盘回车要用 TryVkToScanCodeEx(vk, true, out)。
      *out = 0x001C;
      return true;
    case kVkSpace:
      *out = 0x0039;
      return true;

    // 导航键（全部是 E0 扩展键）。
    case kVkHome:
      *out = WithExtended(0x47);
      return true;
    case kVkEnd:
      *out = WithExtended(0x4F);
      return true;
    case kVkPrior:
      *out = WithExtended(0x49);
      return true;
    case kVkNext:
      *out = WithExtended(0x51);
      return true;
    case kVkLeft:
      *out = WithExtended(0x4B);
      return true;
    case kVkUp:
      *out = WithExtended(0x48);
      return true;
    case kVkRight:
      *out = WithExtended(0x4D);
      return true;
    case kVkDown:
      *out = WithExtended(0x50);
      return true;
    case kVkInsert:
      *out = WithExtended(0x52);
      return true;
    case kVkDelete:
      *out = WithExtended(0x53);
      return true;

    // 小键盘运算符：Divide 是 E0 0x35，其余非扩展。
    case kVkMultiply:
      *out = 0x0037;
      return true;
    case kVkAdd:
      *out = 0x004E;
      return true;
    case kVkSeparator:
      *out = 0x0053;
      return true;
    case kVkSubtract:
      *out = 0x004A;
      return true;
    case kVkDecimal:
      *out = 0x0053;
      return true;
    case kVkDivide:
      *out = WithExtended(0x35);
      return true;

    default:
      return false;
  }
}

bool TryVkToScanCodeEx(std::uint32_t vk, bool extended, ScanCode* out) noexcept {
  if (!TryVkToScanCode(vk, out)) {
    return false;
  }
  // 只有 VK_RETURN 需要扩展位来区分「主键盘回车 / 小键盘回车」；
  // 方向键等的 E0 位已经由表决定，重复置位无意义，反向（VK_SHIFT + extended）反而是错的。
  if (extended && vk == kVkReturn) {
    *out = static_cast<ScanCode>(*out | kScanCodeExtendedFlag);
  }
  return true;
}

}  // namespace input
}  // namespace nycdesk
