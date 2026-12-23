// 服务管道监听实例的会话归属（纯逻辑）。
//
// 为什么单独抽出来：快速用户切换/重新登录后，旧会话的管道实例指向旧会话的管道名，
// 新会话的宿主永远等不到服务（表现是「服务未安装」）。「会话号变了就全部释放重建」
// 这条判据要能在 MinGW 单测里钉住，不用真的做一次快速用户切换。
#pragma once

namespace nycdesk::unlock {

enum class PipeSessionAction {
  kKeep,     // pending 实例属于当前会话，继续用
  kRebuild,  // 会话号变了（或还没建过）：释放旧实例，按当前会话重建
  kWait,     // 当前没有交互会话：释放全部实例并等待
};

// pending_session = 现有 pending 实例所属的会话号（-1 = 还没有实例）。
// current_session = 本轮算出的目标会话号（< 0 = 没有交互会话）。
PipeSessionAction NextPipeSessionAction(int pending_session, int current_session);

}  // namespace nycdesk::unlock
