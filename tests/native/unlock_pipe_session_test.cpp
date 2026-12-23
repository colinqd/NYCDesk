// 服务管道监听实例的会话归属：会话号变了必须全部释放重建（NYCD-352 F-03）。
//
// 反向验证：把 NextPipeSessionAction 改成恒返回 kKeep，下面 rebuild 用例变红；
// 改成恒 kRebuild，keep 用例变红。

#include "mini_test.hpp"
#include "nycdesk/unlock/pipe_session.hpp"

using nycdesk::unlock::NextPipeSessionAction;
using nycdesk::unlock::PipeSessionAction;

TEST(unlock_pipe_session_keeps_instances_for_same_session) {
  CHECK(NextPipeSessionAction(1, 1) == PipeSessionAction::kKeep);
  CHECK(NextPipeSessionAction(0, 0) == PipeSessionAction::kKeep);
}

TEST(unlock_pipe_session_rebuilds_when_session_changes) {
  // 快速用户切换：会话 1 → 2，旧实例指向旧会话的管道名，必须全部释放重建。
  CHECK(NextPipeSessionAction(1, 2) == PipeSessionAction::kRebuild);
  CHECK(NextPipeSessionAction(2, 1) == PipeSessionAction::kRebuild);
  // 首次建实例（还没有 pending）也是「按当前会话建」。
  CHECK(NextPipeSessionAction(-1, 2) == PipeSessionAction::kRebuild);
}

TEST(unlock_pipe_session_waits_when_no_interactive_session) {
  CHECK(NextPipeSessionAction(1, -1) == PipeSessionAction::kWait);
  CHECK(NextPipeSessionAction(-1, -1) == PipeSessionAction::kWait);
}
