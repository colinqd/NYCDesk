// set-1 扫描码 → Linux evdev 键码（KEY_*）映射。
//
// 扫描码语义的唯一权威是 native/common/include/nycdesk/input/keymap.hpp：
//   * wire 上的键是 set-1 扫描码，E0 扩展位记在 bit 0x0100（见 media/scancode.hpp）；
//   * 本文件不重新定义合法性规则，直接复用 input::ValidateScanCode，避免两份口径漂移。
//
// 为什么要单独一张表：evdev 的 KEY_* 与 set-1 扫描码**没有**线性对应（例如 A=30 而
// 扫描码是 0x1E），只能查表；同一低字节在有/无 E0 时也是不同物理键
// （0x004B = 小键盘 4，0x014B = 方向左），所以查表必须带扩展位。
//
// 纯函数、不 include 任何 X11/linux/input.h：没有 Linux 桌面的机器也能单测。

#ifndef NYCDESK_LINUX_MEDIA_KEYMAP_EVDEV_HPP_
#define NYCDESK_LINUX_MEDIA_KEYMAP_EVDEV_HPP_

#include <cstdint>

#include "nycdesk/common/status.hpp"
#include "nycdesk/common/types.hpp"

namespace nycdesk {
namespace linux_media {

// 把 wire 的 set-1 扫描码翻译成 Linux input_event.code（KEY_* 数值）。
//
// 返回值：
//   * Ok              —— 写 *out（evdev 键码）；
//   * InvalidArgument —— out 为空 / 扫描码非法（规则同 input::ValidateScanCode）；
//   * NotFound        —— 扫描码合法但本表未收录（调用方应丢弃该键，不能猜一个键码）。
// 失败时**不改动** *out（和 input::TryVkToScanCode 同一约定，避免注入上一次的残留键）。
Status TryScanCodeToEvdev(ScanCode code, std::uint16_t* out) noexcept;

}  // namespace linux_media
}  // namespace nycdesk

#endif  // NYCDESK_LINUX_MEDIA_KEYMAP_EVDEV_HPP_
