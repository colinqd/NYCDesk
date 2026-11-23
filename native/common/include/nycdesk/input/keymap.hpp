// ScanCode 校验与 VK→set-1 扫描码兼容表（P1-6）。
//
// 两件事必须分清：
//   * **正常路径**（P1 起）只用扫描码：Dart/Android 构造 `Input.scan_code`，宿主直接注入。
//     这条路径**不需要** VK，也不该经过本文件 —— 契约 `docs/contracts.md` §4 是唯一权威。
//   * **`--legacy-vk` 兼容路径**：旧客户端只能给虚拟键码，才用 `TryVkToScanCode` 翻译一次。
//     表只覆盖常用键，未收录的 VK 一律返回 false（宁可拒绝，也不要猜一个扫描码）。
//
// 校验规则与 `nycdesk/media/scancode.hpp` 完全一致（那里是唯一实现，本文件只做 Status 包装）：
//   * 低字节 `0x00` 非法（set-1 没有这个键）；
//   * 保留位非 0 非法（高字节只允许 `0x00` / `0x01`）；
//   * `0xE04B` / `0xE11C` / `0x1E00` 这类「把 E0 前缀或扩展位放高字节」的值必须拒收。

#ifndef NYCDESK_INPUT_KEYMAP_HPP_
#define NYCDESK_INPUT_KEYMAP_HPP_

#include <cstdint>

#include "nycdesk/common/status.hpp"
#include "nycdesk/common/types.hpp"

namespace nycdesk {
namespace input {

// 扫描码合法性：Ok / InvalidArgument（规则见文件头）。
Status ValidateScanCode(ScanCode code) noexcept;

// 常用 VK（Win32 虚拟键码）→ set-1 扫描码（含 E0 扩展位，按 contracts.md §4 的 bit8 记法）。
// 仅用于 `--legacy-vk` 兼容输入；成功返回 true 并写 *out，未知 VK 返回 false 且不改动 *out。
//
// ⚠ 小键盘回车没有独立的 VK：Windows 用 `VK_RETURN` + 原始事件的 E0 扩展位区分。
//   本函数只有 vk 一个入参，因此 `VK_RETURN` 映射为主键盘回车 `0x001C`；
//   需要小键盘回车 `0x011C` 时调用 `TryVkToScanCodeEx(vk, true, out)`。
bool TryVkToScanCode(std::uint32_t vk, ScanCode* out) noexcept;

// 带扩展位的版本：`extended` 表示原始事件带 E0 前缀。
// 只有「同一 VK 对应两种物理键」的 `VK_RETURN` 会因此改判为小键盘回车 `0x011C`；
// 其余键的 E0 位由表决定，忽略该参数（否则 VK_SHIFT 之类会被错误置上扩展位）。
bool TryVkToScanCodeEx(std::uint32_t vk, bool extended, ScanCode* out) noexcept;

}  // namespace input
}  // namespace nycdesk

#endif  // NYCDESK_INPUT_KEYMAP_HPP_
