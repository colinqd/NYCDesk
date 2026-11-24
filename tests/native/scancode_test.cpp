// ScanCode 编码规则的拒收用例（团队 2026-11-23 裁决 C：保留 bit 0x0100，`0xE04B` 必须拒收）。
//
// 为什么这些用例比「恒等映射对不对」更重要：
//   `0xE04B` 这类「把 E0 前缀当高字节」的值**低字节恰好也是合法扫描码**（0x4B = 小键盘 4），
//   所以一个只会 `code & 0xFF` 的实现不会崩、也不会报错，它只会**静默注入错键**。
//   错键比不按键难排查一个数量级（用户以为是系统卡了），所以这里把「拒收」钉成契约。
//
// 覆盖矩阵（三组「看起来像 E0 前缀」的错误值 + 三个正确值 + 两个边界）：
//   正确：0x001E（A，非扩展）、0x014B（Left，扩展）、0x011C（小键盘回车，扩展）
//   拒收：0xE04B / 0xE11C（E0 当高字节）、0x024B（保留位乱填）
//   边界：0x0000（扫描码 0 非法）、0x0100（只有扩展位没有扫描码）

#include <cstdint>

#include "mini_test.hpp"
#include "nycdesk/media/scancode.hpp"

namespace {

using nycdesk::IsExtendedScanCode;
using nycdesk::IsValidScanCode;
using nycdesk::kScanCodeExtendedFlag;
using nycdesk::ScanCode;
using nycdesk::ScanCodeByte;

// 裁决 C 的三个错误写法：必须拒收。
constexpr ScanCode kBadE0Left = 0xE04B;    // 「E0 前缀当高字节」的左方向键
constexpr ScanCode kBadE0Enter = 0xE11C;   // 同一个错误写法的小键盘回车
constexpr ScanCode kBadReserved = 0x024B;  // 保留位（bit9）被置位

}  // namespace

TEST(scancode_accepts_contract_examples) {
  // docs/contracts.md §4 表格里的三个例子：语义必须与文档逐位一致。
  // A：set-1 0x1E，非扩展。
  CHECK(IsValidScanCode(0x001E));
  CHECK(!IsExtendedScanCode(0x001E));
  CHECK_EQ(ScanCodeByte(0x001E), static_cast<std::uint8_t>(0x1E));

  // Left：0x4B + E0 扩展位。⚠ 是 0x014B，不是 0xE04B。
  CHECK(IsValidScanCode(0x014B));
  CHECK(IsExtendedScanCode(0x014B));
  CHECK_EQ(ScanCodeByte(0x014B), static_cast<std::uint8_t>(0x4B));

  // 小键盘回车：0x1C + 扩展位，与主键盘回车 0x001C 是**不同**的键（这正是扩展位存在的理由）。
  CHECK(IsValidScanCode(0x011C));
  CHECK(IsExtendedScanCode(0x011C));
  CHECK_EQ(ScanCodeByte(0x011C), static_cast<std::uint8_t>(0x1C));
  CHECK(IsValidScanCode(0x001C));
  CHECK(!IsExtendedScanCode(0x001C));
  CHECK(ScanCodeByte(0x011C) == ScanCodeByte(0x001C));  // 低字节相同、语义不同 —— 扩展位是唯一区分
}

TEST(scancode_rejects_e0_prefix_as_high_byte) {
  // 裁决 C 的核心：0xE04B / 0xE11C 必须 InvalidArgument。
  // 判别力：一个只做 `code & 0xFF` 的实现会返回 true（低字节合法），这条用例就红了。
  CHECK(!IsValidScanCode(kBadE0Left));
  CHECK(!IsValidScanCode(kBadE0Enter));

  // 说明「为什么低字节合法也不够」：两个错误值的低字节恰好都是合法扫描码，静默注入不会报错。
  CHECK_EQ(ScanCodeByte(kBadE0Left), static_cast<std::uint8_t>(0x4B));  // 小键盘 4
  CHECK_EQ(ScanCodeByte(kBadE0Enter), static_cast<std::uint8_t>(0x1C));  // 小键盘回车

  // ⚠ 两个错误值的 bit8 恰好不同，这正是「先判合法性、再拆位」的理由：
  //   0xE04B = 1110_0000_0100_1011 → bit8 = 0 → 取位实现会认为「非扩展」，
  //            于是把 0x4B 当普通键注入 = 静默按下小键盘 4（最危险的一种：不报错、键错了）；
  //   0xE11C = 1110_0001_0001_1100 → bit8 = 1 → 取位实现会认为「扩展」，
  //            注入成扩展 0x1C，同样不是用户按的那个键。
  // 所以这两个断言不是「扩展位判断对不对」，而是「非法值在拆位之前就被挡掉」：
  CHECK(!IsExtendedScanCode(kBadE0Left));  // bit8 为 0：连扩展标志都没置上
  CHECK(IsExtendedScanCode(kBadE0Enter));  // bit8 为 1：位是对的，值仍然非法
  // 结论：`IsExtendedScanCode` 只回答「bit8 是否置位」，**不代表值合法**；
  // 平台层必须先 IsValidScanCode，再用 IsExtendedScanCode（input_win.cpp::Key 就是这个顺序）。
}

TEST(scancode_rejects_reserved_bits) {
  // 0x024B：bit9 被置位（保留位）。必须拒收 —— 否则「保留位必须为 0」这句话就是空的。
  CHECK(!IsValidScanCode(kBadReserved));
  // 更高位同理（0x8000 之类），逐位确认不是只挡了 0x02 这一个值。
  CHECK(!IsValidScanCode(0x044B));
  CHECK(!IsValidScanCode(0x104B));
  CHECK(!IsValidScanCode(0x8000 | 0x4B));
  // 只置扩展位、不填扫描码：非法。
  CHECK(!IsValidScanCode(0x0100));
}

TEST(scancode_rejects_zero_scan_code) {
  // 扫描码 0x00 非法：set-1 里没有这个键，发出去等于空事件，白白占一次注入。
  CHECK(!IsValidScanCode(0x0000));
  // 低字节 0x00 + 扩展位也是 0x0100，已经在上面那条覆盖；这里确认「只看低字节」的实现会漏掉它。
  CHECK_EQ(ScanCodeByte(0x0100), static_cast<std::uint8_t>(0x00));
}

TEST(scancode_flag_comes_from_generated_header) {
  // 「常量来自生成头」这条契约的可执行形式：如果有人在 schema 里把 scancode_extended_bit 改掉，
  // 这条会先红（而不是等到真机按键错位）。scancode.hpp 里另有 static_assert 做编译期同款检查。
  CHECK_EQ(kScanCodeExtendedFlag, static_cast<ScanCode>(256));
  CHECK_EQ(kScanCodeExtendedFlag, static_cast<ScanCode>(nycdesk::protocol::kScancodeExtendedBit));
  // 位不重叠：低字节那边取 0xFF，扩展位是 0x0100，二者 AND 必为 0。
  CHECK_EQ(static_cast<unsigned>(nycdesk::kScanCodeMask & kScanCodeExtendedFlag), 0u);
}
