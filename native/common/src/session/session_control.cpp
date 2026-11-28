#include "nycdesk/session/session_control.hpp"

namespace nycdesk {
namespace session {

const char* PrivacyScreenOutcomeName(PrivacyScreenOutcome outcome) noexcept {
  switch (outcome) {
    case PrivacyScreenOutcome::Applied:
      return "applied";
    case PrivacyScreenOutcome::Degraded:
      return "degraded";
    case PrivacyScreenOutcome::Unsupported:
      return "unsupported";
    case PrivacyScreenOutcome::Failed:
      return "failed";
  }
  return "unknown";
}

PrivacyScreenControl::PrivacyScreenControl(SessionControlBackend* backend) : backend_(backend) {}

PrivacyScreenControl::~PrivacyScreenControl() {
  // 析构也走 Shutdown：进程正常收尾时这条路径最容易被忘掉，而忘了的后果是用户的
  // 屏幕上留着一层擦不掉的黑色窗口（窗口本身归进程，进程没了才会一起没）。
  Shutdown();
}

PrivacyScreenControl::Update PrivacyScreenControl::Set(bool enabled) {
  Update update;
  update.enabled = active_;
  if (backend_ == nullptr) {
    // 没有平台实现时**不能**假装成功：主控端会据此显示「隐私屏已开启」，
    // 而被控端屏幕上一片正常 —— 用户以为防住了旁人，其实什么都没有。
    update.ok = !enabled;
    update.outcome = enabled ? PrivacyScreenOutcome::Unsupported : PrivacyScreenOutcome::Applied;
    update.enabled = false;
    return update;
  }

  PrivacyScreenResult result{};
  const Status applied = backend_->SetPrivacyScreen(enabled, &result);
  update.outcome = result.outcome;
  update.os_error = result.os_error;
  if (enabled) {
    // 只有「真的上屏了」才算 active：Applied 与 Degraded 都表示遮罩在屏幕上，
    // 差别只在它有没有被排除出捕获。Unsupported/Failed 一律当作没上屏 ——
    // 把失败记成「遮罩在」的代价是会话结束时去撤一个不存在的窗口（撤不掉只能报错），
    // 更糟的是界面会把需求当成了事实。
    active_ = IsOk(applied) && (result.outcome == PrivacyScreenOutcome::Applied ||
                                result.outcome == PrivacyScreenOutcome::Degraded);
    capture_excluded_ = IsOk(applied) && result.outcome == PrivacyScreenOutcome::Applied;
    update.ok = active_;
  } else {
    // 撤掉失败也要把本端的事实改掉：用户要求的是「不要遮罩」，平台层撤不掉是它的
    // 错误（会原样传给调用方），但本端不能因此继续认为「遮罩应该在」。
    active_ = false;
    capture_excluded_ = false;
    update.ok = IsOk(applied) && result.outcome == PrivacyScreenOutcome::Applied;
  }
  update.enabled = active_;
  update.capture_excluded = capture_excluded_;
  return update;
}

void PrivacyScreenControl::Shutdown() {
  if (!active_ || backend_ == nullptr) {
    active_ = false;
    return;
  }
  PrivacyScreenResult result{};
  (void)backend_->SetPrivacyScreen(false, &result);
  active_ = false;
  capture_excluded_ = false;
}

}  // namespace session
}  // namespace nycdesk
