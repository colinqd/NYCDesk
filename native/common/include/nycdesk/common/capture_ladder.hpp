// **Windows 捕获回退阶梯**：WGC 显示器 → DXGI 复制 → WGC 窗口 → GDI 兜底。
//
// 这是一条**平台专属**的阶梯，不是「通用捕获阶梯」：四个档位名（WGC / DXGI / WGC 窗口 / GDI）
// 都是 Windows 的 API 家族，`level_` 从 WgcDisplay 起算，`kLastLevel` 停在 GdiDesktop。
// 把它当成三端通用的形状会得到两个假结论（NYCD-46 在 Linux 上实测过）：
//   * 只有一档 X11 的平台上，Report(Black) 会一路尝试「切到 DxgiDuplication」这类本平台
//     不存在的目标，事件日志里于是出现从未发生过的切换；
//   * `CaptureLadder::level_` 永远不会等于 `X11Shm`，于是 `MediaStats.level` 成了第二处真相。
//
// 所以 Linux 侧**刻意不使用它**：只复用它的判据部件 —— `BlackFrameDetector` 判「这一帧是不是黑」、
// `LadderPolicy.black_frames_to_fallback` 判「黑到什么程度算故障」，不复用这条四级形状
// （见 native/linux_media/media_engine_linux.hpp 的文件头）。`CaptureLevel::X11Shm` 只是给平台
// 报级别用的枚举值，**不在**这条阶梯里；插在末尾正是因为 kLastLevel 仍停在 GdiDesktop，
// Linux 的加入一字未改 Windows 的回退链。
//
// 纯决策器：**不自己调平台 API**。真正的切源动作由平台层注入的 SwitchFn 完成，
// 这样「连续 8 帧黑是否切、1.5s 内是否重复切、GDI 再失败是否放弃」全部可以用 FakeClock
// 确定性验证，不需要一台 Windows 机器。

#ifndef NYCDESK_COMMON_CAPTURE_LADDER_HPP_
#define NYCDESK_COMMON_CAPTURE_LADDER_HPP_

#include <cstdint>
#include <functional>

#include "nycdesk/common/clock.hpp"
#include "nycdesk/common/status.hpp"

namespace nycdesk {

enum class CaptureLevel : std::uint8_t {
  WgcDisplay = 0,     // 首选：WGC 显示器捕获（CAD/硬件加速窗口的可见性最好）
  DxgiDuplication = 1,
  WgcWindow = 2,
  GdiDesktop = 3,     // 兜底：一定能出图，但可能全黑（Session 0 / 全屏独占）
  // Linux 的「一块屏直读」：XShm（服务端直写共享段）优先，取不到 SHM 时退 XGetImage。
  // 为什么必须单独一档而不是复用 GdiDesktop：这两个级别在指标里含义完全不同 ——
  // GdiDesktop 是「WGC/DXGI 都失败后的兜底」，出现它本身就是降级信号；Linux 上
  // XShm 是**正常路径**，借用 GdiDesktop 会让性能分析把 Linux 机器全判成降级，
  // 并让人去查一条并不存在的 Windows 回退链（W3.3 报告 Needs 第 1 条）。
  //
  // 位置在 GdiDesktop 之后、不插在中间：既有的 capture_ladder 用
  // `static_cast<int>(level) + 1` 表示「下一级」，把 X11Shm 插进序列会让 Windows 的
  // 回退链凭空多出一级（它的 kLastLevel 仍是 GdiDesktop，语义一字未改）。
  X11Shm = 4,
  // 锁屏画面（SYSTEM 助手从 Winlogon 安全桌面采集、经共享段交给宿主）。
  // 与 X11Shm 一样**不在** Windows 的回退链里：它不是「WGC 失败后的下一档」，
  // 而是「会话锁定期间唯一正确的源」。会话层按锁状态显式切换，阶梯不负责它。
  LockScreen = 5,
};

const char* CaptureLevelName(CaptureLevel level) noexcept;

enum class CaptureVerdict : std::uint8_t {
  Content = 0,
  Black = 1,
  NoFrame = 2,
  InitFailed = 3,
};

enum class LadderAction : std::uint8_t {
  Keep = 0,        // 保持当前级别
  SwitchLevel = 1, // 已切到下一级（成功）
  RetrySameLevel = 2,
  GiveUp = 3,      // 已无级别可退
};

struct LadderPolicy {
  std::uint8_t black_frames_to_fallback{8};
  std::uint16_t min_ms_between_switches{1500};
  std::uint8_t max_init_failures_per_level{2};
  // 切源失败后的重试冷却（QA F5）。
  //
  // min_ms_between_switches 只覆盖「成功后多久才能再切」，而切源失败既不更新
  // last_switch_us_ 也不改级别，于是每来一帧都会重新调一次 switch_fn ——
  // 目标级别起不来时，30fps 就变成每秒 30 次 WGC/DXGI Initialize（真的会拖垮 GPU 驱动）。
  // 这个窗口只约束「尝试」频率，不影响「成功切换」的防抖。
  std::uint16_t min_ms_between_init_attempts{500};
  bool allow_gdi_final{true};
};

struct LadderEvent {
  CaptureLevel from{};
  CaptureLevel to{};
  std::uint32_t streak{0};  // 触发本次切换的连续计数（黑帧数或初始化失败数）
};

class CaptureLadder {
 public:
  using SwitchFn = std::function<Status(CaptureLevel)>;
  using EventFn = std::function<void(const LadderEvent&)>;

  CaptureLadder(LadderPolicy policy, SwitchFn switch_fn, EventFn event_fn, Clock& clock);

  // 纯决策入口：返回该做什么，不做任何平台调用。
  LadderAction Report(CaptureVerdict verdict);

  // SetPeerLocked 同步「对端已锁屏」（SessionFlags.peer_locked，QA F8）。
  //
  // 锁屏后的黑屏是**预期行为**：把它算成黑帧会让阶梯一路降级到 GDI，解锁后画面回来了
  // 也回不到 WGC（阶梯只降不升）。所以锁定期间 Report(Black) 不计 streak、不切换；
  // 解锁时清零 streak，避免锁屏期间攒下的计数在解锁瞬间触发降级。
  //
  // 注意：NoFrame **不**豁免。锁屏通常还是会给帧（黑帧），而「一帧都没有」是采集链路
  // 真的挂了，跟锁屏无关 —— 两者混在一起就等于把最严重的故障一起豁免掉。
  void SetPeerLocked(bool locked) noexcept;
  bool peer_locked() const noexcept { return peer_locked_; }

  CaptureLevel current() const noexcept { return level_; }
  bool exhausted() const noexcept { return exhausted_; }
  std::uint32_t switches() const noexcept { return switches_; }
  void Reset() noexcept;

 private:
  // 尝试降级到下一级；debounce / 重试冷却不通过时返回 Keep 或 RetrySameLevel（不清零 streak）。
  LadderAction TryAdvance(std::uint64_t now_us, std::uint32_t streak);

  LadderPolicy policy_;
  SwitchFn switch_fn_;
  EventFn event_fn_;
  Clock& clock_;
  CaptureLevel level_{CaptureLevel::WgcDisplay};
  std::uint8_t black_streak_{0};
  std::uint8_t init_fail_streak_{0};
  std::uint32_t switches_{0};
  std::uint64_t last_switch_us_{0};
  bool has_switched_{false};
  bool exhausted_{false};
  // 上一次「尝试切源」的时间（含失败）。与 last_switch_us_ 分开：成功切换要防抖 1.5s，
  // 失败重试只要冷却 500ms，两者的语义和数值都不同。
  std::uint64_t last_init_attempt_us_{0};
  bool has_init_attempt_{false};
  bool peer_locked_{false};
};

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_CAPTURE_LADDER_HPP_
