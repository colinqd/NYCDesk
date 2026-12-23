#include "nycdesk/unlock/pipe_session.hpp"

namespace nycdesk::unlock {

PipeSessionAction NextPipeSessionAction(int pending_session, int current_session) {
  if (current_session < 0) {
    return PipeSessionAction::kWait;
  }
  if (pending_session != current_session) {
    return PipeSessionAction::kRebuild;
  }
  return PipeSessionAction::kKeep;
}

}  // namespace nycdesk::unlock
