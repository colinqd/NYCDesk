// 隐私屏「禁用本地键鼠」的过滤判定（纯逻辑，平台层只负责取标志位与装钩子）。
//
// 为什么判定必须抽成纯函数：低级钩子（WH_KEYBOARD_LL / WH_MOUSE_LL）的回调只能在真桌面上
// 跑，而「吞本地物理输入、放行远程注入」这条口径一旦写反，表现是远程控制完全失灵或
// 本地键鼠完全锁死 —— 两种都只能在真机上撞到。把「带注入标志就放行」抽出来，MinGW 单测
// 就能把正反两面都钉住，平台层只剩「取 flags → 调这里」。
//
// 注入标志（Windows）：
//   * 键盘 KBDLLHOOKSTRUCT.flags：LLKHF_INJECTED (0x10) / LLKHF_LOWER_IL_INJECTED (0x02)
//   * 鼠标 MSLLHOOKSTRUCT.flags：LLMHF_INJECTED (0x01) / LLMHF_LOWER_IL_INJECTED (0x02)
// 远程注入走 SendInput，正常带 INJECTED；低完整性进程注入带 LOWER_IL_INJECTED。
// 两者都算注入事件，必须放行（否则远程操作会被自己的隐私屏吞掉）。
//
// 局限（如实写在这里，不假装钩子能挡住一切）：
//   * Raw Input / 驱动级输入可能绕过低级钩子；
//   * 触摸 / 笔转鼠标事件是否带 INJECTED 标志需真机验证；
//   * Ctrl+Alt+Del（SAS）由系统直接送到 Winlogon 安全桌面，钩子不跨桌面，拦不了 ——
//     这是天然逃生口，不是缺陷。

#ifndef NYCDESK_SESSION_INPUT_BLOCK_HPP_
#define NYCDESK_SESSION_INPUT_BLOCK_HPP_

#include <cstdint>

namespace nycdesk {
namespace session {

// 平台标志位里是否带任一注入位。injected_mask 由平台层按键盘/鼠标各自的常量传入。
inline bool IsInjectedInputFlags(std::uint32_t flags, std::uint32_t injected_mask) noexcept {
  return (flags & injected_mask) != 0;
}

// true = 吞掉这条低级钩子事件；false = 放行（CallNextHookEx）。
// 只吞非注入事件：本地物理键鼠被挡住，远程 SendInput 注入照常落到应用上。
inline bool ShouldSwallowLocalInput(bool injected) noexcept { return !injected; }

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_INPUT_BLOCK_HPP_
