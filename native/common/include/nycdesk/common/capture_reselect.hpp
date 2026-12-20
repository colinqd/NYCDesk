// 「同一级重建到什么时候该放弃这一级」的纯决策。
//
// 背景（NYCD-322 实测）：锁屏→解锁之后，DXGI 的复制会话每帧 `ACCESS_LOST`（0x887A0026），
// 而「同一级重建」每次都能把 `DuplicateOutput` 建起来、`Init` 返回 Ok —— 于是会话层以为
// 自己在修复，实际上重建出来的是一个每帧都失效的会话：160+ 次重建、12 分钟黑屏，
// 直到宿主重启（换回 WGC）才恢复。
//
// 结论：**同一级重建连续失败就不能再假设这一级还成立**。它可能只是「在这一次桌面切换之后
// 不成立」，而阶梯的顶端（WGC）此刻是成立的 —— 所以动作是「按阶梯从头再探一次」，
// 而不是「继续重建」也不是「只往下退一档」。
//
// 这里只回答两个问题（不调平台 API，可用 FakeClock 确定性验证）：
//   1. 现在该重探了吗（次数阈值）；
//   2. 重探该按什么顺序试（阶梯原顺序，跳过刚刚失败的那一级）。

#ifndef NYCDESK_COMMON_CAPTURE_RESELECT_HPP_
#define NYCDESK_COMMON_CAPTURE_RESELECT_HPP_

#include <cstdint>
#include <vector>

#include "nycdesk/common/capture_ladder.hpp"

namespace nycdesk {

struct CaptureReselectPolicy {
  // 3 次：退避窗口是 250 → 500 → 1000ms（FaultBackoffPolicy 的默认值），第三次重建落在
  // 约 1.75s —— 正好压在「解锁后 2s 内画面回来」的预算内。1 次太急（一次 ACCESS_LOST
  // 抖动不该换后端），更大就超出预算。
  std::uint8_t attempts_before_reselect{3};
};

// 现在该「从头再探阶梯」还是「在同一级重建」。attempts 是**同一次故障以来**的重建次数
// （FaultBackoff::attempts()），健康取帧后会被清零。
bool CaptureReselectDue(const CaptureReselectPolicy& policy, std::uint32_t attempts) noexcept;

// 从头再探时的尝试顺序：阶梯原顺序（首选在前），把 current 挪到**最后**一位。
// 为什么不是「跳过 current」：WGC 与 DXGI 同时坏时会一直在两者之间振荡，GDI 永远轮不到
// （人审 325 的 low）。把 current 留作最后一个候选，既不会反复试它，也不会让别的档缺席。
std::vector<CaptureLevel> CaptureReselectOrder(const std::vector<CaptureLevel>& ladder,
                                               CaptureLevel current);

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_CAPTURE_RESELECT_HPP_
