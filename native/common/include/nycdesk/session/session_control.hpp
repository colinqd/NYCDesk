// 会话控制：把「锁本机会话」与「本机隐私遮罩」收成会话层可测的一小块。
//
// 边界（与 capture/input 同一条纪律）：
//   * 平台层（native/win_media）只做 OS 调用：LockWorkStation()、建/撤全屏置顶窗口、
//     SetWindowDisplayAffinity。它不认识协议、不认识会话、不打印业务日志格式。
//   * 本文件（common）持有**状态机**：隐私遮罩的期望状态、实际状态、降级标记与
//     「会话结束时一定撤掉」这条不变量。任何一端都不能替另一端做判断。
//
// 为什么隐私遮罩必须走 common 的状态机而不是让平台层记个 bool：
//   遮罩是否还留在用户屏幕上，是**会话生命周期**的事实，不是窗口的事实。连接断了、
//   对端退了、进程要退出，撤遮罩的三条路径都在会话层；把状态留在平台层，就等于让
//   三条路径各自记得去调一次「撤掉」，漏一条就是一个用户擦不掉的黑屏。

#ifndef NYCDESK_SESSION_SESSION_CONTROL_HPP_
#define NYCDESK_SESSION_SESSION_CONTROL_HPP_

#include <cstdint>

#include "nycdesk/common/status.hpp"

namespace nycdesk {
namespace session {

// 隐私遮罩的结果分类。与 Status 分开：
//   * Applied  —— 遮罩已上屏，且已从本进程的捕获路径里排除（远端仍看得到真实画面）；
//   * Degraded —— 遮罩上去了，但排除失败：远端**也会**看到一片黑，功能实际上没用。
//     「按下去了、看起来也对」与「真的有用」在这里必须能分开，否则主控端会把降级
//     当成成功展示给用户 —— 那正是本功能最容易骗过验收的一种假绿。
enum class PrivacyScreenOutcome : std::uint8_t {
  Applied = 0,
  Degraded = 1,
  Unsupported = 2,
  Failed = 3,
};

const char* PrivacyScreenOutcomeName(PrivacyScreenOutcome outcome) noexcept;

struct PrivacyScreenResult {
  PrivacyScreenOutcome outcome{PrivacyScreenOutcome::Unsupported};
  // 平台层的原始错误码（Windows 是 GetLastError；其它平台 0）。
  // 单独带出来是因为「排除失败」在日志里不加这个数字就只剩一句「降级了」。
  std::uint32_t os_error{0};
};

// 平台钩子。实现只在平台层；common 只认这个接口（与 InputBackend / CaptureBackend 同一模式）。
class SessionControlBackend {
 public:
  virtual ~SessionControlBackend() = default;

  // 锁定本机会话。失败时 *os_error 带平台错误码（0 = 该平台没有错误码可给）。
  // 注意：成功返回**不代表**能解锁 —— 锁屏后输入通道必然中断到有人在本机解锁为止，
  // 那是 Winlogon 安全桌面的架构事实，不是本实现能绕过的。
  virtual Status LockScreen(std::uint32_t* os_error) = 0;

  // 显示 / 撤掉隐私遮罩。必须幂等：同值重复调用不叠加窗口、不报错。
  virtual Status SetPrivacyScreen(bool enabled, PrivacyScreenResult* result) = 0;
};

// 隐私遮罩的会话级状态机。语义只有三条：
//   1. 打开：交给平台层，成功才把 active 置 true；
//   2. 关闭：交给平台层，无论平台层说什么都把 active 置 false（撤掉失败时保留
//      「本端已经不该显示遮罩」这个事实，同时把错误如实返回给调用方）；
//   3. Shutdown（会话结束 / 析构）：只要还开着就必须再撤一次。
// 为什么第 2 条与第 3 条分开写：第 2 条是用户请求，第 3 条是兜底；把兜底塞进
// Set(false) 会让「用户关了但撤失败」被记成两件事，日志里再也对不上。
class PrivacyScreenControl {
 public:
  struct Update {
    bool ok{false};
    bool enabled{false};
    bool capture_excluded{false};
    std::uint32_t os_error{0};
    PrivacyScreenOutcome outcome{PrivacyScreenOutcome::Unsupported};
  };

  // backend 可空：空 = 本端没有这条能力，任何启用请求都按 Unsupported 失败。
  explicit PrivacyScreenControl(SessionControlBackend* backend);
  ~PrivacyScreenControl();

  PrivacyScreenControl(const PrivacyScreenControl&) = delete;
  PrivacyScreenControl& operator=(const PrivacyScreenControl&) = delete;

  Update Set(bool enabled);

  // 会话结束 / 进程收尾：还开着就撤掉。幂等。
  void Shutdown();

  bool active() const noexcept { return active_; }
  // 上一次成功应用的结果。「远端也会黑」的降级状态要留到关掉为止，便于 UI/日志说明。
  bool capture_excluded() const noexcept { return capture_excluded_; }

 private:
  SessionControlBackend* backend_{nullptr};
  bool active_{false};
  bool capture_excluded_{false};
};

}  // namespace session
}  // namespace nycdesk

#endif  // NYCDESK_SESSION_SESSION_CONTROL_HPP_
