// 「连续故障 → 按退避重试」的唯一实现（捕获与编码两条故障通道各用一个实例）。
//
// 为什么需要这个类：捕获与编码故障在会话层是**可恢复**的 —— DXGI 复制会话失效后重新 Init
// 就好（见 capture_dxgi.cpp 文件头：access_lost 之后本类只报错，重建必须由上层发起），
// 编码器重建一次也就恢复了。而「可恢复」不等于「立刻能恢复」：
//
//   * 一帧偶发错误不该触发重建 —— 重建捕获会丢掉一整份复制会话，重建编码器会让 GOP 归零、
//     下一帧必须出 IDR，代价是画面顿一下；
//   * 每帧都重试更不行 —— 30fps 就变成每秒 30 次 WGC/DXGI Initialize，会把 GPU 驱动拖进
//     重试风暴（同一个原因，见 capture_ladder.hpp 的 min_ms_between_init_attempts）。
//
// 所以判据只有两条：**连续**故障达到阈值，且距上次尝试已经过了指数退避窗口。
// 纯状态机 + 注入 Clock，可以用 FakeClock 确定性验证，不需要真机器按键复现。
//
// 与 CaptureLadder 的分工：那个类决定「黑到什么程度换哪一级捕获」，本类决定
// 「同一级什么时候再试一次」。两者都不碰平台 API。

#ifndef NYCDESK_COMMON_FAULT_BACKOFF_HPP_
#define NYCDESK_COMMON_FAULT_BACKOFF_HPP_

#include <cstdint>

#include "nycdesk/common/clock.hpp"

namespace nycdesk {

struct FaultBackoffPolicy {
  // 连续多少次故障才动手。2 的取值理由：单帧错误（一次 BitBlt 失败、一次 ACCESS_LOST 抖动）
  // 在真机上会自己好，不值得付重建的代价；连续两帧都坏说明后端确实需要重建。
  std::uint8_t faults_before_retry{2};
  std::uint16_t first_retry_ms{250};
  std::uint16_t max_retry_ms{4000};
};

class FaultBackoff {
 public:
  FaultBackoff(FaultBackoffPolicy policy, Clock& clock);

  // 记一次故障。返回 true = 现在就动手恢复（阈值已达且退避窗口已过）。
  bool NoteFault();

  // 只查询「现在到点了吗」，不改状态。用于「故障已经记过、但这一拍才有机会重建」的路径
  // （例如编码器已经为空，主循环每拍都要问一次能不能重建）。
  bool DueNow() const;

  // 已经健康（成功取帧 / 成功编码）：清零，退避回到起点。
  void NoteHealthy();

  std::uint32_t faults() const noexcept { return faults_; }
  std::uint32_t attempts() const noexcept { return attempts_; }
  // 当前退避窗口（毫秒）：日志与断言都用它，别在别处再算一遍。
  std::uint32_t retry_delay_ms() const noexcept { return delay_ms_; }

 private:
  FaultBackoffPolicy policy_;
  Clock& clock_;
  std::uint32_t faults_{0};
  std::uint32_t attempts_{0};
  std::uint32_t delay_ms_;
  std::uint64_t next_attempt_us_{0};
  bool has_attempt_{false};
};

}  // namespace nycdesk

#endif  // NYCDESK_COMMON_FAULT_BACKOFF_HPP_
