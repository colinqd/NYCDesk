// 桌面看门狗判据的纯逻辑用例。
//
// 红证（2026-12-22 P0 黑屏）：恢复动作原来只挂在解锁助手的退出路径上，而那一刻会话还
// 锁着 —— `SwitchDesktop(Default)` 在锁屏态必然失败。助手退出后桌面停在 Winlogon，
// 用户后来在本机解锁，Windows 并不会把它切回来。修法是把恢复搬到一个常驻看门狗上，
// 判据是「会话已解锁 + 输入桌面还在安全桌面上」。
//
// 下面四条断言分别钉住三种「长得像该动手、其实不该」的现场，以及一条该动手的。
#include "mini_test.hpp"
#include "nycdesk/unlock/desktop_restore.hpp"

namespace {

using nycdesk::unlock::ShouldRestoreDefaultDesktop;

}  // namespace

// 该动手的那一条：上膛了、LogonUI 确认不在、输入桌面还是 Winlogon。
TEST(unlock_desktop_restore_acts_after_unlock) {
  CHECK(ShouldRestoreDefaultDesktop("Winlogon", /*logonui_known=*/true,
                                    /*logonui_running=*/false, /*armed=*/true));
  // 大小写不敏感：桌面名由系统给，但 `IsSecureDesktopName` 一直是这个口径。
  CHECK(ShouldRestoreDefaultDesktop("WINLOGON", true, false, true));
}

// 已经在 Default 上：什么都不做（切一次是空动作，但会打断用户正在做的拖拽）。
TEST(unlock_desktop_restore_skips_default_desktop) {
  CHECK(!ShouldRestoreDefaultDesktop("Default", true, false, true));
  // 别的桌面名（屏保之类）不是我们造成的，不碰。
  CHECK(!ShouldRestoreDefaultDesktop("Screensaver", true, false, true));
  CHECK(!ShouldRestoreDefaultDesktop("", true, false, true));
}

// 还锁着：`SwitchDesktop(Default)` 在锁屏态必然失败，而且会把用户正在输的口令界面弄没。
TEST(unlock_desktop_restore_skips_locked_session) {
  CHECK(!ShouldRestoreDefaultDesktop("Winlogon", true, /*logonui_running=*/true, true));
}

// 「LogonUI 不在」只有在枚举完整时才算数。判错方向的代价不对称：误切会把锁屏界面弄没。
TEST(unlock_desktop_restore_skips_unknown_logonui) {
  CHECK(!ShouldRestoreDefaultDesktop("Winlogon", /*logonui_known=*/false,
                                     /*logonui_running=*/false, true));
}

// 没上膛就不动手：UAC 的安全桌面**也叫 Winlogon**，而那时会话是解锁态、LogonUI 也不在 ——
// 与「我们的助手把桌面留在 Winlogon 上」在判据上完全一样。只有我们发起过解锁尝试才可能是后者。
TEST(unlock_desktop_restore_skips_when_not_armed) {
  CHECK(!ShouldRestoreDefaultDesktop("Winlogon", true, false, /*armed=*/false));
}
