#include "nycdesk/unlock/desktop_restore.hpp"

#include "nycdesk/unlock/inject_guard.hpp"

namespace nycdesk::unlock {

bool ShouldRestoreDefaultDesktop(const std::string& input_desktop, bool desktop_known,
                                 bool logonui_known, bool logonui_running, bool armed) {
  if (!armed) {
    return false;
  }
  if (!logonui_known || logonui_running) {
    return false;
  }
  // 读不到桌面名：最可能是「输入桌面是安全桌面，我们没权限打开它」。这时不能判「不是
  // 安全桌面」—— 那正好是唯一需要动手的场合。
  if (!desktop_known) {
    return true;
  }
  return IsSecureDesktopName(input_desktop);
}

}  // namespace nycdesk::unlock
