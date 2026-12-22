#include "nycdesk/unlock/desktop_restore.hpp"

#include "nycdesk/unlock/inject_guard.hpp"

namespace nycdesk::unlock {

bool ShouldRestoreDefaultDesktop(const std::string& input_desktop, bool logonui_known,
                                 bool logonui_running, bool armed) {
  if (!armed) {
    return false;
  }
  if (!logonui_known || logonui_running) {
    return false;
  }
  return IsSecureDesktopName(input_desktop);
}

}  // namespace nycdesk::unlock
