// ScanCode 的编码规则与校验（契约 docs/contracts.md §4 的唯一代码实现）。
//
// 为什么单独一个头文件、而不是塞进 media/interfaces.hpp：
//   * 校验逻辑必须是**纯函数**，才能在没有 `SendInput` 的机器上（MinGW / CI）被单测覆盖；
//     `interfaces.hpp` 是抽象接口，带上它等于把平台头也拖进测试 TU；
//   * 规则同时被「注入方」（Android/host 构造 scan_code）与「实现方」（WinInput::Key 校验）
//     使用，放一处才不会两边各写一套 if。
//
// 编码（团队 2026-11-23 裁决 C 定稿，**不采用** 0xE04B 记法）：
//   bit 0x00FF   set-1 扫描码本体（0x00 非法）
//   bit 0x0100   E0 前缀扩展位（不是「高字节 = 0xE0」）
//   其余位       保留，必须为 0；出现非 0 值一律拒收
//
// 为什么不用 0xE04B（「把 E0 前缀当成高字节」的私有记法）：
//   1. Windows 原生语义就是 `KEYBDINPUT.wScan`（1 字节）+ `KEYEVENTF_EXTENDEDKEY`（独立标志），
//      bit 0x0100 与它同构，映射是恒等变换、没有歧义；
//   2. 0xE04B 这种「自解释」记法会让 P1-6 的 Linux/Android 映射表作者误以为可以直传 ——
//      而 evdev / Android keycode 与 set-1 **没有**直接对应，必须过映射表；
//   3. 0x4B + 0x0100 = 0x014B ≠ 0xE04B，两者**不等价**：照 0xE04B 发出去，`extended` 为假、
//      低字节是 0x4B，会被静默注入成小键盘 `4`。宁可拒收（InvalidArgument），也不要静默注入错键。

#ifndef NYCDESK_MEDIA_SCANCODE_HPP_
#define NYCDESK_MEDIA_SCANCODE_HPP_

#include <cstdint>

#include "nycdesk/common/types.hpp"
#include "nycdesk/protocol_gen.hpp"

namespace nycdesk {

// 低字节是扫描码本体（0x01..0x7F 常见；0x00 非法）。
inline constexpr ScanCode kScanCodeMask = 0x00FF;
// E0 扩展位：直接取生成常量，本头文件与平台层都不写 0x0100 这个字面量。
inline constexpr ScanCode kScanCodeExtendedFlag = protocol::kScancodeExtendedBit;
// 保留位：低字节与扩展位之外的所有位都必须为 0。
inline constexpr ScanCode kScanCodeKnownMask = static_cast<ScanCode>(kScanCodeMask | kScanCodeExtendedFlag);
inline constexpr ScanCode kScanCodeReservedMask = static_cast<ScanCode>(~kScanCodeKnownMask);

// 生成常量必须正好是 bit8，且与低字节不重叠；不一致就**编译失败**，
// 而不是等真机按键错位才发现（这是「常量来自生成头」那条契约的可执行形式）。
static_assert(kScanCodeExtendedFlag == 0x0100u, "scancode_extended_bit 必须是 bit 0x0100（见 docs/contracts.md §4）");
static_assert((kScanCodeMask & kScanCodeExtendedFlag) == 0u, "扩展位不得与扫描码低字节重叠");

// E0 扩展键吗（Windows 侧对应 KEYEVENTF_EXTENDEDKEY）。
constexpr bool IsExtendedScanCode(ScanCode code) noexcept { return (code & kScanCodeExtendedFlag) != 0u; }

// 取扫描码本体（注入时填 KEYBDINPUT.wScan 的那个字节）。
constexpr std::uint8_t ScanCodeByte(ScanCode code) noexcept {
  return static_cast<std::uint8_t>(code & kScanCodeMask);
}

// 合法吗：保留位全 0，且扫描码本体非 0。
// ⚠ 0xE04B / 0xE11C / 0x024B 这些「看起来像 E0 前缀」的值在这里全部为 false —— 这是刻意的。
constexpr bool IsValidScanCode(ScanCode code) noexcept {
  return (code & kScanCodeReservedMask) == 0u && ScanCodeByte(code) != 0u;
}

}  // namespace nycdesk

#endif  // NYCDESK_MEDIA_SCANCODE_HPP_
